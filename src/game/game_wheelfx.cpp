// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 13: "replays do not show effects from wheels (which are seenable in game)"): what the
 * wheels leave and throw up – the skid marks (render/skidmarks.h), the splash and the wake in water
 * (game/wading.h), the tyre smoke, the dust and the road spray (render/wheelfx.h), the motorcycle's lean, the dirt,
 * the skid and rough-road sound – from one description of the wheels (ReplayFx, game/replay.h): the live vehicle's
 * in a drive, the recorded one's in its replay.
 */
#include <algorithm>
#include <cmath>
#include <memory>

#include "audio/audio.h"
#include "game/c26.h"
#include "game/game.h"
#include "game/replay.h"
#include "game/serviceworld.h"
#include "game/settings.h"
#include "game/wading.h"
#include "game/weather.h"
#include "render/bike.h"
#include "render/skidmarks.h"
#include "render/wheelfx.h"
#include "sim/ground.h"
#include "sim/vehicle/vehicle.h"

namespace fs {

Game::C26& Game::laneC() {
  if (!c26) c26 = std::make_shared<C26>();
  return *c26;
}

ReplayFx Game::wheelsNow() {
  ReplayFx fx;
  const Vehicle& v = *vehicle;
  fx.radius = v.spec.wheelRadius;
  const double lag = PHYS_DT / std::max(1, v.substeps);
  for (size_t i = 0; i < 4; i++) {
    fx.wheels[i] = v.wheels[i];
    // (a wheel's place is the one its suspension was worked out at – the start of the last substep; the body, and
    //  the model drawn, went on by that substep since: without this a mark or smoke begins v · h behind the tyre,
    //  a quarter of a metre at 100 km/h)
    fx.wheels[i].hx += v.vel[0] * lag;
    fx.wheels[i].hy += v.vel[1] * lag;
    fx.wheels[i].hz += v.vel[2] * lag;
    const WheelState& w = fx.wheels[i];
    fx.water[i] = wading ? wheelDepth(wading->depth.at(w.hx, w.hz), app.tiles->heightAt(w.hx, w.hz), w.hy - fx.radius) : 0;
    // (asked only of a wheel that can leave or throw up something: rolling, or sliding on the spot)
    fx.hard[i] = !(w.contact && (std::abs(v.speed) > 0.5 || w.skid > 0.1 || std::abs(w.slipRatio) > 0.1)) || (ground && ground->hard(w.hx, w.hz, w.hy - fx.radius + 0.5));
  }
  fx.speed = v.speed;
  fx.yaw = v.yaw;
  if (const PlayerBike* bike = dynamic_cast<const PlayerBike*>(&model())) fx.lean = bike->leaning();
  fx.dirt = services ? services->dirt : 0;
  fx.wet = weatherNow().wet;
  fx.rpm = v.rpm;
  fx.load = v.engineLoad;
  fx.engine = v.engineRunning;
  return fx;
}

void Game::wheelEffects(double dt, bool driven) {
  C26& lc = laneC();
  if (!skidMarks) {
    skidMarks = std::make_unique<SkidMarks>();
    app.scene->add(skidMarks->mesh);
  }
  if (!lc.wheelFx) {
    lc.wheelFx = std::make_unique<WheelFx>();
    app.scene->add(lc.wheelFx->points);
  }
  const ReplayView* rp = state == "replay" ? replay.get() : nullptr;
  // the wheels: the vehicle's own while it is driven, the recorded ones while its replay plays
  const ReplayFx* fx = rp && lc.fx ? &*lc.fx : nullptr;
  ReplayFx live;
  if (!fx && driven && vehicle && !rp) {
    live = wheelsNow();
    fx = &live;
  }
  SkidMarks::Wheels w;
  if (fx) {
    w.wheels = &fx->wheels;
    w.wheelRadius = fx->radius;
    w.width = def->model == "motorcycle" ? 0.12 : def->model == "car" ? 0.2 : 0.28;
    w.slipRatioPeak = vehicle ? vehicle->spec.slipRatioPeak : 0.1;
    w.speed = fx->speed;
  }
  // (a paused replay lays nothing: the wheels stand; a mark is laid where the ground was hard then)
  if (fx && rp) {
    const ReplayFx& f = *fx;
    skidMarks->update(time, w, [&f](double x, double, double z) {
      size_t best = 0;
      double bestD = 1e18;
      for (size_t i = 0; i < 4; i++) {
        const double d = std::hypot(f.wheels[i].hx - x, f.wheels[i].hz - z);
        if (d < bestD) bestD = d, best = i;
      }
      return f.hard[best];
    });
  } else skidMarks->update(time, w, [this](double x, double y, double z) { return ground && ground->hard(x, z, y + 0.5); });
  // the smoke, the dust, the spray – not on the low presets (as the water's spray)
  const bool effects = !lowGraphics(settings.quality);
  lc.wheelFx->light = app.sky.hemi->intensity / 1.2;
  if (fx && effects && (!rp || rp->playing)) {
    WheelFx::Input in;
    in.speed = fx->speed;
    in.yaw = fx->yaw;
    in.wet = fx->wet;
    in.snow = snowOnGround();
    for (size_t i = 0; i < 4; i++) {
      const WheelState& wh = fx->wheels[i];
      in.wheels[i] = WheelFx::Wheel{.contact = wh.contact,
                                    .x = wh.hx,
                                    .y = wh.hy - fx->radius,
                                    .z = wh.hz,
                                    .slide = SkidMarks::strength(wh, w.slipRatioPeak, fx->speed),
                                    .slip = wh.slipRatio,
                                    .hard = fx->hard[i],
                                    .water = fx->water[i]};
    }
    lc.wheelFx->update(rp ? dt * rp->speed : dt, &in);
  } else lc.wheelFx->update(rp && !rp->playing ? 0 : dt, nullptr);
}

void Game::replayEffects(double dt) {
  ReplayView* rp = replay.get();
  if (!rp) return;
  C26& lc = laneC();
  lc.fx = rp->fx();
  // the clock was put elsewhere: what the wheels laid and threw up since goes
  if (lc.seeks != rp->seeks) {
    lc.seeks = rp->seeks;
    if (skidMarks) skidMarks->clear();
    if (lc.wheelFx) lc.wheelFx->clear();
    wading->spray.clear();
  }
  const bool effects = !lowGraphics(settings.quality);
  const double light = app.sky.hemi->intensity / 1.2;
  const double step = rp->playing ? dt * rp->speed : 0;
  if (!lc.fx) {
    wading->show(step, nullptr, {0, 0, 0, 0}, effects, light);
    if (lc.sound) audio->suspend();
    lc.sound = false;
    return;
  }
  const ReplayFx& fx = *lc.fx;
  VehicleModel& model = this->model();
  // a motorcycle leans as it did
  if (PlayerBike* bike = dynamic_cast<PlayerBike*>(&model)) bike->setLean(fx.lean);
  // as dirty as it was then
  if (services) services->showDirt(fx.dirt, model);
  // the splash and the wake
  Wading::Body body;
  for (size_t i = 0; i < 4; i++) body.wheels[i] = {fx.wheels[i].hx, fx.wheels[i].hy, fx.wheels[i].hz, fx.wheels[i].contact};
  body.speed = fx.speed;
  body.yaw = fx.yaw;
  body.x = rp->pose[0];
  body.z = rp->pose[2];
  body.wheelRadius = fx.radius;
  wading->show(step, &body, fx.water, effects, light);
  // the sound: the engine, the tyres' squeal, the rough road – while it plays (the pause had it silent)
  if (rp->playing) {
    if (!lc.sound) audio->start();
    lc.sound = true;
    double skid = 0;
    double rough = 1;
    for (const WheelState& wh : fx.wheels) {
      skid = std::max(skid, wh.skid);
      rough = std::max(rough, wh.grip < 0.75 ? 2.4 : 1.0);
    }
    AudioState a;
    a.rpm = fx.rpm;
    a.load = fx.load;
    a.engineRunning = fx.engine;
    a.speed = fx.speed;
    a.skid = skid;
    a.rough = rough;
    a.braking = visual.brake;
    a.reversing = visual.reversing;
    audio->update(a);
  } else if (lc.sound) {
    audio->suspend();
    lc.sound = false;
  }
}

}  // namespace fs
