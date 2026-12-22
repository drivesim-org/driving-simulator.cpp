// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/spectate.ts @ v1.7.7 (lineWay, Watcher – transitSource and lineTakeOver: game/transitsource.cpp)
#include "game/spectate.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/geom.h"
#include "core/js.h"
#include "engine/engine.h"
#include "input/input.h"
#include "sim/rail.h"
#include "sim/traffic.h"
#include "world/buslines.h"
#include "world/lanes.h"

namespace fs {

using dom::El;
using dom::el;

std::optional<TourPreview> lineWay(TransitSource& src, const TakeOver& at) {
  std::vector<float> line;
  double metres = 0;
  for (int w : at.ways) {
    const TransitCourse c = src.wayCourse(w);
    if (!c) continue;
    for (size_t i = 0; i + 1 < c->size(); i += 2) {
      line.push_back((*c)[i]);
      line.push_back((*c)[i + 1]);
    }
    metres += courseLength(*c);
  }
  const size_t L = line.size();
  if (at.ways.empty() || L < 4) return std::nullopt;
  const Spot end = at.end ? *at.end
                          : Spot{line[L - 2], line[L - 1], std::atan2(-(static_cast<double>(line[L - 2]) - line[L - 4]), -(static_cast<double>(line[L - 1]) - line[L - 3])), std::nullopt};
  TourPreview out;
  out.plan.ways.assign(at.ways.begin() + 1, at.ways.end());
  out.plan.metres = metres;
  out.plan.fresh = metres;
  out.plan.again = 0;
  out.plan.valued = metres;
  out.line = std::move(line);
  out.from = at.ways[0];
  out.end = SpawnJson{.name = "", .x = end.x, .z = end.z, .yaw = end.yaw, .kind = "street", .rough = false, .g = ""};
  return out;
}

// ---------------------------------------------------------------- Watcher

Watcher::Watcher(const WatchRequest& r, WatchHost host) : req(r), h_(std::move(host)) {
  update(0);
  showBar();
}

Watcher::~Watcher() { dispose(); }

std::string Watcher::t(const std::string& key, const TrParams& p) const { return tr(key, h_.lang(), p); }

std::optional<TripState> Watcher::timetableTrip() {
  const Timetable* tt = h_.source->timetable();
  if (!tt) return std::nullopt;
  const ServiceTime now = h_.source->now();
  const std::vector<TripState> list = req.kind == "tram" ? tripsAt(*tt, req.line, now) : busTripsAt(*tt, req.line, now);
  for (const TripState& q : list)
    if (q.pattern == req.pattern && std::abs(q.t0 - req.t0) < 1) return q;
  return std::nullopt;
}

std::optional<Spot> Watcher::spotOfTrip(const TripState& trip) {
  const TimetablePattern& p = *trip.pattern;
  const auto at = [](const std::vector<int>& v, int i) { return i >= 0 && static_cast<size_t>(i) < v.size() ? v[static_cast<size_t>(i)] : -1; };
  return spotOf(*h_.source, TripSpot{.kind = req.kind,
                                     .line = req.line,
                                     .fromStop = at(p.lineStops, trip.from),
                                     .toStop = at(p.lineStops, trip.to),
                                     .fromPlace = at(p.places, trip.from),
                                     .toPlace = at(p.places, trip.to),
                                     .standing = trip.standing,
                                     .frac = trip.frac});
}

void Watcher::update(double dt) {
  clock_ += dt;
  const bool haveVehicle = (req.kind == "tram" ? tram() != nullptr : bus() != nullptr);
  // 3.0.0: while following the timetable phantom (!haveVehicle), refresh every frame for silky 60 FPS motion instead of 2 Hz snaps
  if (!haveVehicle || clock_ - tripAt_ > 0.5 || tripAt_ < 0) {
    tripAt_ = clock_;
    if (startsWith(req.trip, "nvv:") && h_.source->realClock() && h_.source->nvvLive()) {
      if (const std::optional<NvvLiveVehicle> lv = h_.source->nvvLive()->findAt(req.trip.substr(4), plat::dateMs())) {
        spot_ = Spot{lv->x, lv->z, lv->yaw, std::nullopt};
      }
    } else {
      trip_ = timetableTrip();
      const std::optional<Spot> s = trip_ ? spotOfTrip(*trip_) : std::nullopt;
      if (s) spot_ = s;
    }
  }
  RailTraffic& rail = h_.rail();
  Traffic& traffic = h_.traffic();
  // (2.2 – issue #3 item 8: the vehicle by its id, which is never given twice – 1.7.7 held the vehicle itself; the
  //  port held its address, and a vehicle made after one was freed may get that: 2.1.3 checked the trip besides)
  if (req.kind == "tram") {
    RailVehicle* tram = this->tram();
    if (!tram)
      for (const auto& v : rail.vehicles)
        if (v->trip == req.trip) {
          tram = v.get();
          break;
        }
    // (the traffic of the trams did not bring it – it has enough about: it is put on its tracks here)
    if (!tram && spot_ && trip_ && h_.ready(spot_->x, spot_->z)) {
      waited_ += dt;
      if (waited_ > 1.5) {
        waited_ = 0;
        tram = placeTram(rail, *trip_);
      }
    }
    tramId_ = tram ? tram->id : 0;
    rail.keepId = tramId_;
  } else {
    TrafficCar* bus = this->bus();
    // (the buses of the timetables are put on their roads by the traffic itself: src/game/timedtransit.ts)
    if (!bus)
      for (TrafficCar* c : traffic.cars)
        if (c->bus && c->bus->trip == req.trip) {
          bus = c;
          break;
        }
    if (!bus && spot_ && trip_ && h_.ready(spot_->x, spot_->z)) bus = placeBus(traffic);
    busId_ = bus ? bus->id : 0;
    traffic.keepId = busId_;
  }
  // where it is now (with smooth handover between phantom and newly spawned physical vehicle)
  const WatchAt prev = at;
  const bool prevReady = atReady_;
  const bool realNow = locate();
  if (realNow) {
    if (prevReady && !wasReal_) {
      const double jump = std::hypot(at.x - prev.x, at.z - prev.z);
      if (jump > 0.1 && jump < 45.0) {
        blendX_ = prev.x - at.x;
        blendY_ = prev.y - at.y;
        blendZ_ = prev.z - at.z;
        blendYaw_ = wrapAngle(prev.yaw - at.yaw);
        blendLeft_ = 0.45;
      }
    }
    if (blendLeft_ > 0 && dt > 0) {
      blendLeft_ = std::max(0.0, blendLeft_ - dt);
      const double decay = std::exp(-dt * 9.0);
      blendX_ *= decay;
      blendY_ *= decay;
      blendZ_ *= decay;
      blendYaw_ *= decay;
      if (blendLeft_ <= 0) blendX_ = blendY_ = blendZ_ = blendYaw_ = 0;
    }
    atReady_ = true;
    wasReal_ = true;
    // the traffic comes and goes round its last car (behind it, a "player" is in nobody's way)
    if (RailVehicle* tram = this->tram()) {
      const RailCar& r = tram->cars.back();
      setGhost(r.x, r.y, r.z, r.yaw);
    } else if (TrafficCar* bus = this->bus()) setGhost(bus->x, bus->y, bus->z, bus->yaw);
  } else if (spot_) {
    const double gy = h_.ground(spot_->x, spot_->z);
    const double ty = std::isfinite(gy) ? gy : (atReady_ ? at.y : 0.0);
    if (!atReady_ || std::hypot(spot_->x - at.x, spot_->z - at.z) > 60.0) {
      at.x = spot_->x;
      at.y = ty;
      at.z = spot_->z;
      at.yaw = spot_->yaw;
      atReady_ = true;
    } else {
      const double kp = dt > 0 ? 1.0 - std::exp(-dt * 12.0) : 1.0;
      const double ky = dt > 0 ? 1.0 - std::exp(-dt * 7.0) : 1.0;
      const double ka = dt > 0 ? 1.0 - std::exp(-dt * 6.0) : 1.0;
      at.x += (spot_->x - at.x) * kp;
      at.z += (spot_->z - at.z) * kp;
      at.y += (ty - at.y) * ky;
      at.yaw = wrapAngle(at.yaw + wrapAngle(spot_->yaw - at.yaw) * ka);
    }
    wasReal_ = false;
    blendLeft_ = 0;
    blendX_ = blendY_ = blendZ_ = blendYaw_ = 0;
    setGhost(at.x, at.y, at.z, at.yaw);
  }
}

RailVehicle* Watcher::tram() const {
  RailVehicle* v = tramId_ ? h_.rail().byId(tramId_) : nullptr;
  return v && v->trip == req.trip ? v : nullptr;
}

TrafficCar* Watcher::bus() const {
  if (!busId_) return nullptr;
  for (TrafficCar* c : h_.traffic().cars)
    if (c->id == busId_) return c->bus && c->bus->trip == req.trip ? c : nullptr;
  return nullptr;
}

bool Watcher::locate() {
  if (const RailVehicle* tram = this->tram()) {
    length_ = consistLength(*tram->consist);
    // (the middle of the tram – its front leads the way)
    const RailCar& c = tram->cars[(tram->cars.size() - 1) / 2];
    const RailCar& f = tram->cars[0];
    at.x = c.x;
    at.y = c.y;
    at.z = c.z;
    at.yaw = f.yaw;
    return true;
  }
  if (const TrafficCar* bus = this->bus()) {
    // (as it is drawn: eased through the corners of its way – sim/smoothpose.ts)
    at.x = (bus->drawn ? bus->drawn->x : bus->x) + blendX_;
    at.y = bus->y + blendY_;
    at.z = (bus->drawn ? bus->drawn->z : bus->z) + blendZ_;
    at.yaw = wrapAngle((bus->drawn ? bus->drawn->yaw : bus->yaw) + blendYaw_);
    return true;
  }
  return false;
}

void Watcher::setGhost(double x, double y, double z, double yaw) {
  PlayerState& g = ghost;
  g.x = x;
  // (high above: the cars of the traffic neither give way to it nor run into it)
  g.y = y + 30;
  g.z = z;
  g.yaw = yaw;
}

RailVehicle* Watcher::placeTram(RailTraffic& rail, const TripState& trip) {
  const LineJson* line = h_.source->tramLine(req.line);
  const TimetablePattern& p = *trip.pattern;
  const auto stopAt = [&](int k) -> const std::pair<int, double>* {
    if (!line || k < 0 || static_cast<size_t>(k) >= p.lineStops.size()) return nullptr;
    const int i = p.lineStops[static_cast<size_t>(k)];
    return i >= 0 && static_cast<size_t>(i) < line->stops.size() ? &line->stops[static_cast<size_t>(i)] : nullptr;
  };
  const std::pair<int, double>* a = stopAt(trip.from);
  const std::pair<int, double>* b = stopAt(trip.to);
  if (!b) b = a;
  if (!a || !b) return nullptr;
  const std::optional<LineSpot> sp = rail.lineSpot(req.line, PathMark{a->first, a->second}, PathMark{b->first, b->second}, trip.standing ? 0 : trip.frac);
  if (!sp) return nullptr;
  RailVehicle* v = rail.spawnAt(sp->path, sp->s, sp->dir, trip.standing ? 0 : 6);
  if (!v) return nullptr;
  v->trip = req.trip;
  v->line = RailLineAt{.index = req.line, .k = sp->k};
  return v;
}

TrafficCar* Watcher::placeBus(Traffic& traffic) {
  const std::optional<Spot>& s = spot_;
  if (!s || !h_.lanes) return nullptr;
  BusLines* lines = h_.source->busLines();
  const BusLine* line = lines && req.line >= 0 && static_cast<size_t>(req.line) < lines->lines.size() ? lines->lines[static_cast<size_t>(req.line)] : nullptr;

  auto pickLaneOn = [&](int w, bool allowOpposite) -> Lane* {
    if (w < 0) return nullptr;
    const int eid = w >> 1;
    if (eid < 0 || static_cast<size_t>(eid) >= h_.lanes->edgeLanes.size()) return nullptr;
    const LaneGraph::EdgeLanes* el = h_.lanes->edgeLanes[static_cast<size_t>(eid)];
    if (!el) return nullptr;
    auto pick = [](const std::vector<Lane*>& ls) -> Lane* {
      for (Lane* l : ls)
        if (l && l->idx == 0 && l->len >= 0.5) return l;
      for (Lane* l : ls)
        if (l && l->len >= 0.5) return l;
      return nullptr;
    };
    if (Lane* l = pick((w & 1) == 0 ? el->fwd : el->back)) return l;
    if (allowOpposite) return pick((w & 1) == 0 ? el->back : el->fwd);
    return nullptr;
  };

  Lane* lane = nullptr;
  int useK = s->k ? *s->k : 0;
  // Tier 1: exact route way at spot->k
  if (line && s->k && *s->k >= 0 && static_cast<size_t>(*s->k) < line->ways.size()) {
    lane = pickLaneOn(line->ways[static_cast<size_t>(*s->k)], false);
  }
  // Tier 2: adjacent route ways (k +/- 1..4), or nearest loaded way on the bus line when spot->k was lost in betweenPlaces()
  if (!lane && line && !line->ways.empty()) {
    if (s->k) {
      for (int off = 1; off <= 4 && !lane; off++) {
        for (int dir : {1, -1}) {
          const int kk = *s->k + off * dir;
          if (kk >= 0 && static_cast<size_t>(kk) < line->ways.size()) {
            if (Lane* l = pickLaneOn(line->ways[static_cast<size_t>(kk)], false)) {
              lane = l;
              useK = kk;
              break;
            }
          }
        }
      }
    } else {
      double bestD2 = 90.0 * 90.0;
      for (size_t kk = 0; kk < line->ways.size(); kk++) {
        Lane* l = pickLaneOn(line->ways[kk], false);
        if (!l || !l->edge) continue;
        PolyProjection pr;
        projectOnPolyline(l->edge->pl, s->x, s->z, pr);
        if (pr.d2 < bestD2) {
          bestD2 = pr.d2;
          lane = l;
          useK = static_cast<int>(kk);
        }
      }
    }
  }
  // Tier 3: allow opposite direction on exact way (contraflow / one-way bus corridors)
  if (!lane && line && s->k && *s->k >= 0 && static_cast<size_t>(*s->k) < line->ways.size()) {
    lane = pickLaneOn(line->ways[static_cast<size_t>(*s->k)], true);
  }
  // Tier 4: nearest drivable lane within 90 m aligned best with s->yaw
  if (!lane) {
    double bestScore = 1e9;
    const double fx = -std::sin(s->yaw), fz = -std::cos(s->yaw);
    PolySample smp;
    for (Lane* l : h_.lanes->lanes) {
      if (!l || !l->edge || l->len < 1.0) continue;
      PolyProjection pr;
      projectOnPolyline(l->edge->pl, s->x, s->z, pr);
      if (pr.d2 > 90.0 * 90.0) continue;
      samplePolyline(l->edge->pl, pr.s, smp);
      const double dirSign = l->dir > 0 ? 1.0 : -1.0;
      const double dot = smp.tx * dirSign * fx + smp.tz * dirSign * fz;
      const double score = std::sqrt(pr.d2) + (dot < 0 ? 25.0 : 0.0);
      if (score < bestScore) {
        bestScore = score;
        lane = l;
      }
    }
  }
  if (!lane || !lane->edge) return nullptr;
  PolyProjection proj;
  projectOnPolyline(lane->edge->pl, s->x, s->z, proj);
  const double along = lane->dir > 0 ? proj.s - lane->s0 : lane->s0 - proj.s;
  const double pad = std::min(1.0, lane->len * 0.45);
  const double safeAlong = std::clamp(along, pad, std::max(0.0, lane->len - pad));
  TrafficCar* car = traffic.addCar(*lane, safeAlong, true, BusOnLine{.ref = req.ref, .to = req.dest, .index = req.line, .k = useK, .off = line && s->k ? 0 : 1});
  if (!car) return nullptr;
  // (it drives off at once if it is under way, not at a crawl – and keeps to its trip's times)
  car->v = trip_ && trip_->standing ? 0 : car->v;
  if (car->bus) car->bus->trip = req.trip;
  return car;
}

void Watcher::step(double dt, const Controls& c) {
  update(dt);
  // (with the free camera the player is looking about, not reaching for the controls: nothing is asked then, and
  // what was pressed meanwhile is no touch once another view is chosen)
  if (view == "free") {
    base_ = Base{.handbrake = c.handbrake, .gear = c.gear};
    armed_ = false;
    return;
  }
  if (!base_) base_ = Base{.handbrake = c.handbrake, .gear = c.gear};
  const bool touched = c.throttle > 0.25 || c.brake > 0.25 || std::abs(c.steer) > 0.4 || std::abs(c.handbrake - base_->handbrake) > 0.5 || c.gear != base_->gear;
  const bool idle = c.throttle < 0.08 && c.brake < 0.08 && std::abs(c.steer) < 0.15;
  if (!dialog_) {
    if (touched && armed_) ask();
    else if (idle) armed_ = true;
  }
  // (the camera key goes through the modes: Game::onAction "view" → watchView – v223/b)
  showBar();
}

// --- v223/b (issue #6 item 3): the game's camera modes while watching ---
const std::string& WatchView::nextView() {
  // (as when driving: the driver's seat → behind → the free camera → …; without a seat: behind ↔ free)
  // (2.6, lane c: riding a line – the driver's seat → a passenger's → behind → free)
  if (view == "cockpit") view = rideSeat ? "passenger" : "chase";
  else if (view == "passenger") view = "chase";
  else if (view == "chase") view = "free";
  else view = seat() ? "cockpit" : "chase";
  return view;
}

void WatchView::seatCamera(Camera& cam, const Controls& c, const WatchSeat& s, const WatchAt* from) const {
  const WatchAt& a = from ? *from : at;
  // (forward is −z turned by the yaw, as the vehicles face: sim/vehicle)
  const double fx = -std::sin(a.yaw), fz = -std::cos(a.yaw);
  const double lx = -std::cos(a.yaw), lz = std::sin(a.yaw);
  cam.near = 0.08;
  cam.fov = 62;
  cam.position.set(a.x + fx * s.fwd + lx * s.left, a.y + s.up, a.z + fz * s.fwd + lz * s.left);
  // (looking round from the seat: the head turns, as in the driver's seat)
  cam.rotation.set(std::max(-1.2, std::min(1.2, c.lookPitch)), a.yaw + c.lookYaw, 0, Euler::YXZ);
  cam.updateProjectionMatrix();
}

std::optional<WatchSeat> Watcher::seat() const {
  // (the cab at the front: a tram's driver in the middle, a bus's on the left – a little behind the windscreen)
  if (req.kind == "tram") return WatchSeat{.fwd = length_ / 2 - 1.4, .up = 2.35, .left = 0};
  return WatchSeat{.fwd = length_ / 2 - 1.1, .up = 2.3, .left = 0.65};
}
// --- end v223/b ---

dom::El watchHideButton(bool hidden, const std::string& label, const std::function<void()>& toggle) {
  El b = el("button", "btn ghost wb-hide", hidden ? "▾" : "▴");
  b.type("button");
  b.title(label);
  b.setAttribute("aria-label", label);
  b.onclick([toggle](dom::Event& e) {
    e.stopPropagation();
    if (toggle) {
      const std::function<void()> fn = toggle;
      fn();
    }
  });
  return b;
}

dom::El watchCamButton(const std::string& view, const std::function<std::string(const std::string&)>& t, const std::function<void()>& next) {
  const std::string name = t(view == "cockpit" ? "viewCockpit" : view == "free" ? "viewFree" : view == "passenger" ? "cam.passenger" : "viewChase");
  El b = el("button", "btn ghost wb-cam", view == "cockpit" ? "👁" : view == "free" ? "🕊" : view == "passenger" ? "💺" : "🎥");
  b.type("button");
  b.title(t("tbCamera") + ": " + name);
  b.setAttribute("aria-label", t("tbCamera") + ": " + name);
  b.onclick([next](dom::Event& e) {
    e.stopPropagation();
    if (next) {
      // (a copy: it may make the bar anew)
      const std::function<void()> fn = next;
      fn();
    }
  });
  return b;
}

void Watcher::camera(Camera& cam, const Controls& c, double dt) {
  locate();
  const WatchAt& a = at;
  const bool isLong = req.kind == "tram";
  // --- 2.6 lane c: a passenger's seat – by a window on the right, some rows behind the cab, looking ahead and out ---
  if (view == "passenger") {
    if (const RailVehicle* rv = tram(); rv && !rv->cars.empty()) {
      const RailCar& f = rv->cars[0];
      const std::vector<CarRole>& roles = carLayout(*rv->consist);
      const double len = roles.empty() ? 8 : roles[0].len;
      const WatchAt car{.x = f.x, .y = f.y, .z = f.z, .yaw = f.yaw};
      seatCamera(cam, c, WatchSeat{.fwd = std::max(0.0, len / 2 - 4.2), .up = 2.05, .left = -0.78}, &car);
    } else seatCamera(cam, c, WatchSeat{.fwd = std::max(0.0, length_ / 2 - 4.4), .up = 2.1, .left = -0.8});
    camReady_ = false;
    return;
  }
  // --- end 2.6 lane c ---
  // (v223/b: the seat; the free camera is the game's – Game::updateCamera)
  if (view == "cockpit") {
    if (const RailVehicle* rv = tram(); rv && !rv->cars.empty()) {
      // (a tram: in the cab of its first car – along the curves the middle of the whole tram is not where the cab is)
      const RailCar& f = rv->cars[0];
      const std::vector<CarRole>& roles = carLayout(*rv->consist);
      const double len = roles.empty() ? 8 : roles[0].len;
      const WatchAt cab{.x = f.x, .y = f.y, .z = f.z, .yaw = f.yaw};
      seatCamera(cam, c, WatchSeat{.fwd = len / 2 - 1.4, .up = 2.35, .left = 0}, &cab);
      camReady_ = false;
      return;
    }
    if (const std::optional<WatchSeat> s = seat()) {
      seatCamera(cam, c, *s);
      camReady_ = false;
      return;
    }
  }

  // Chase camera (default) - behind and above the vehicle
  const double yaw = a.yaw + c.lookYaw;
  const double lift = std::max(0.05, std::min(1.45, 0.3 - c.lookPitch));
  const double dist = std::max(length_ / 2 + (isLong ? 14 : 8), std::min(160.0, c.lookZoom * (isLong ? 2.4 : 1.7)));
  const double up = isLong ? 2.4 : 1.8;
  const double wx = std::sin(yaw) * dist * std::cos(lift);
  const double wy = up + dist * std::sin(lift);
  const double wz = std::cos(yaw) * dist * std::cos(lift);
  if (!camReady_) {
    offX_ = wx;
    offY_ = wy;
    offZ_ = wz;
    camReady_ = true;
  } else {
    const double k = 1 - std::exp(-dt * 5);
    offX_ += (wx - offX_) * k;
    offY_ += (wy - offY_) * k;
    offZ_ += (wz - offZ_) * k;
  }
  const double tx = at.x + offX_;
  double ty = at.y + offY_;
  const double tz = at.z + offZ_;
  const double g = h_.ground(tx, tz);
  if (std::isfinite(g)) ty = std::max(ty, g + 1.5);
  cam.position.set(tx, ty, tz);
  cam.near = 0.3;
  cam.fov = 55;
  cam.lookAt(at.x, at.y + up, at.z);
  cam.updateProjectionMatrix();
}

void Watcher::showBar() {
  const std::optional<TripState>& trip = trip_;
  const TimetablePattern* p = trip ? trip->pattern : nullptr;
  const auto stopName = [&](int i) {
    const std::string s = p && i >= 0 && static_cast<size_t>(i) < p->stops.size() ? p->stops[static_cast<size_t>(i)] : "";
    return s.empty() ? std::string("?") : s;
  };
  const std::string next = !trip || !p          ? t("watchGone")
                           : trip->standing     ? t("transitAt", {{"stop", stopName(trip->from)}})
                                                : t("transitNext", {{"stop", stopName(trip->to)}, {"min", std::max(0.0, jsRound((trip->until - h_.source->now().s) / 60))}});
  const std::string waiting = !tram() && !bus() ? t("watchWaiting") : "";
  const std::string text = req.ref + "|" + req.dest + "|" + next + "|" + waiting + "|" + h_.lang() + "|" + view + "|" + (barHidden_ ? "1" : "0");
  if (bar_ && text == barText_) return;
  barText_ = text;
  const El hud = h_.hud();
  if (!hud) return;
  if (!bar_) {
    bar_ = el("div", "watchbar");
    hud.append(bar_);
    // (what belongs to the player's own vehicle steps back meanwhile: maps.css)
    hud.addClass("watching");
  }
  const El b = bar_;
  b.toggleClass("collapsed", barHidden_);
  b.replaceChildren();
  const std::string colour = lineColour(req.kind, req.ref, {req.colour});
  El badge = el("span", "bm-line " + req.kind, req.ref.empty() ? "?" : req.ref);
  badge.style("background", colour);
  badge.style("color", textOn(colour));
  El hideBtn = watchHideButton(barHidden_, t(barHidden_ ? "watchShowBar" : "watchHideBar"), [this] {
    barHidden_ = !barHidden_;
    showBar();
  });
  if (barHidden_) {
    badge.onclick([this](dom::Event& e) {
      e.stopPropagation();
      barHidden_ = false;
      showBar();
    });
    El camBtn = watchCamButton(view, [this](const std::string& k) { return t(k); }, h_.nextView);
    b.append(badge, camBtn, hideBtn);
    return;
  }
  El what = el("div", "wb-text");
  El title = el("b", "", t(req.kind == "tram" ? "transitTram" : "transitBus") + " " + req.ref + " → " + req.dest);
  const std::string second = waiting.empty() ? t("watchHint") : waiting;
  what.append(title, el("small", "", next.empty() ? second : second.empty() ? next : next + " · " + second));
  El take = el("button", "btn", t("watchTake"));
  take.type("button");
  take.onclick([this](dom::Event& e) {
    e.stopPropagation();
    ask();
  });
  El back = el("button", "btn ghost", t("watchBack"));
  back.type("button");
  back.onclick([this](dom::Event& e) {
    e.stopPropagation();
    // (a copy: going back ends the watching – this watcher goes meanwhile)
    const std::function<void()> fn = h_.back;
    fn();
  });
  // (v223/b, issue #6 item 3: the camera's mode – as the camera key does, V; text: the mode now)
  El camBtn = watchCamButton(view, [this](const std::string& k) { return t(k); }, h_.nextView);
  b.append(badge, what, take, back, camBtn, hideBtn);
}

void Watcher::ask() {
  if (dialog_) return;
  armed_ = false;
  El o = el("div", "overlay watchask");
  El p = el("div", "panel narrow");
  p.append(el("h1", "", t(req.kind == "tram" ? "watchAskTram" : "watchAskBus")), el("p", "", t("watchAskSub", {{"ref", req.ref}, {"dest", req.dest}})));
  El row = el("div", "buttons");
  El yes = el("button", "btn", t("watchYes"));
  yes.type("button");
  yes.onclick([this] {
    closeDialog();
    take();
  });
  El no = el("button", "btn ghost", t("watchNo"));
  no.type("button");
  no.onclick([this] {
    closeDialog();
    // (a copy: going back ends the watching – this watcher goes meanwhile)
    const std::function<void()> fn = h_.back;
    fn();
  });
  El keep = el("button", "btn ghost", t("watchKeep"));
  keep.type("button");
  keep.onclick([this] {
    closeDialog();
    // (what the controls are now counts as untouched)
    base_.reset();
  });
  row.append(yes, no, keep);
  p.append(row);
  o.append(p);
  h_.ui.append(o);
  dialog_ = o;
  yes.focus();
}

void Watcher::closeDialog() {
  if (dialog_) dialog_.remove();
  dialog_ = El();
}

void Watcher::take() {
  const std::optional<TripState>& trip = trip_;
  const TimetablePattern* p = trip ? trip->pattern : nullptr;
  const auto stopName = [&](int i) { return p && i >= 0 && static_cast<size_t>(i) < p->stops.size() ? p->stops[static_cast<size_t>(i)] : std::string(); };
  const std::string stop = !trip || !p ? "" : trip->standing ? stopName(trip->from) : stopName(trip->to);
  TakeOver to;
  const TrafficCar* bus = this->bus();
  if (req.kind == "bus") {
    const int k = bus && bus->bus && bus->bus->line ? bus->bus->line->k : spot_ && spot_->k ? *spot_->k : -1;
    to = lineTakeOver(*h_.source, req.line, k);
  }
  // (a bus: a little to the right of the middle of its road, in its lane – so that it is put facing its way)
  const double right = bus ? 0 : 2;
  to.x = at.x + std::cos(at.yaw) * right;
  to.z = at.z - std::sin(at.yaw) * right;
  to.yaw = at.yaw;
  to.stop = stop;
  // (copies: taking it over ends the watching – this watcher goes meanwhile)
  const WatchRequest r = req;
  const auto fn = h_.takeOver;
  fn(r, to);
}

void Watcher::dispose() {
  closeDialog();
  // (the tram or bus watched is one of the traffic's again)
  if (req.kind == "tram" && tramId_ && h_.rail) {
    RailTraffic& rail = h_.rail();
    if (rail.keepId == tramId_) rail.keepId = 0;
  }
  if (req.kind == "bus" && busId_ && h_.traffic) {
    Traffic& traffic = h_.traffic();
    if (traffic.keepId == busId_) traffic.keepId = 0;
  }
  if (bar_) {
    if (El parent = bar_.parentElement()) parent.removeClass("watching");
    bar_.remove();
  }
  bar_ = El();
}

}  // namespace fs
