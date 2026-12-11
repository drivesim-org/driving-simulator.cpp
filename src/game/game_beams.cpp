// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7 (the headlights: headlights – game.ts:3537–3570)
#include "game/beamplay.h"

#include <algorithm>
#include <cmath>

#include "game/game.h"
#include "game/weather.h"
#include "game/onfoot.h"
#include "game/outdoors.h"
#include "game/openplay.h"
#include "i18n/index.h"
#include "input/input.h"
#include "render/car.h"
#include "render/fleet.h"
#include "render/props.h"
#include "render/skidmarks.h"
#include "render/stopmodels.h"  // (2.6 lane n)
#include "render/weather.h"
#include "sim/ground.h"
#include "sim/hooks.h"
#include "sim/pedestrians.h"
#include "sim/rules.h"
#include "sim/traffic.h"
#include "sim/vehicle/vehicle.h"
#include "world/lanes.h"
#include "world/types.h"
#include "world/world.h"

namespace fs {

void Game::headlights(double dt, VehicleModel* model) {
  Vehicle* v = vehicle.get();
  const bool drive = state == "drive";
  // Trams also run 3D headlights at night, while skipping car §17 beam rule judgements.
  const bool driving = model && (v || tram) && !walker && !aircraft;
  const Controls& c = input->c;
  const bool night = beams->dark() > 0 && traffic;
  const Lane* lane = rules->laneNow();
  const Edge* edge = lane ? lane->edge : nullptr;
  BeamFrame f;
  f.dt = drive ? dt : 0;
  f.driving = driving;
  f.judged = drive && !tram && !(demo && demo->active) && !opens.passenger() && !rules->yard && !rules->site;
  f.root = model ? model->root.get() : nullptr;
  f.front = def->outline.front;
  f.height = def->model == "motorcycle" ? 1 : def->model == "car" ? 0.68 : def->model == "tram" ? 1.05 : 0.95;
  f.halfWidth = def->model == "motorcycle" ? 0.0 : std::max(0.35, def->outline.hw - 0.25);
  f.x = mpos[0];
  f.z = mpos[2];
  f.yaw = v ? v->yaw : 0;
  f.speed = v ? v->speed : 0;
  f.low = tram ? (beams->dark() > 0.02 || c.lowBeam) : c.lowBeam;
  f.high = tram ? false : (lastVisual ? lastVisual->highBeam : false);
  f.lit = edge && (edge->flags & (EF_URBAN | EF_LIT)) != 0;
  f.visibility = weatherNow().visibility;
  f.cheap = settings.graphics.shadows == "off";
  // 2.7.1 / 3.0.0: scale 3D street lights & traffic lighting from graphics preset (0 primitive/verylow .. 5 nomercy)
  const int nightDetail = (settings.quality == "primitive" || settings.quality == "verylow") ? 0
                        : settings.quality == "low"     ? 1
                        : settings.quality == "medium"  ? 2
                        : settings.quality == "high"    ? 3
                        : settings.quality == "ultra"   ? 4
                        : settings.quality == "nomercy" ? 5
                        : (settings.graphics.weatherFx ? 5 : settings.graphics.vehicleDetail ? 4 : settings.graphics.shadows == "off" ? 1 : 3);
  f.nightDetail = nightDetail;
  if (beams->dark() > 0.05 && nightDetail >= 3 && app.camera) {
    const int wantLamps = nightDetail >= 5 ? 6 : nightDetail == 4 ? 4 : 3;
    f.streetLamps = props->lampsNear(app.camera->position.x, app.camera->position.z, static_cast<size_t>(wantLamps), 65.0);
  }
  static const std::vector<TrafficCar*> none;
  f.cars = night ? &traffic->cars : &none;
  if (night) {
    if (traffic->cyclists)
      for (const Cyclist* k : traffic->cyclists->list) f.riders.push_back(BeamUser{k->id, k->x, k->z, k->yaw});
    if (traffic->crowd)
      for (const Walker* p : traffic->crowd->people()) f.riders.push_back(BeamUser{p->id, p->x, p->z, p->yaw});
  }
  f.scene = app.scene;
  f.camera = app.camera.get();
  f.heightPx = app.canvas.num("height");
  f.heightAt = [this](double x, double z) { return app.tiles->heightAt(x, z); };
  const BeamFrameResult r = beams->frame(f);
  // --- 2.2.3 / 2.7.1: street lights at night (volumetric 3D cones + coronas + warm road pools) ---
  props->setNight(beams->dark(), settings.quality != "verylow", nightDetail, f.visibility);
  stopLampsNight(beams->dark());  // (2.6 lane n: … and the lamps of the stops that have one)
  // skid marks (issue #6 item 10): the wheels of the vehicle driven – not the tram's, on its rails
  // --- 2.6 lane c: … and of a replay, with the smoke, the dust and the spray (game_wheelfx.cpp) ---
  wheelEffects(dt, driving && drive && !tram);
  // the lights in the wet road ("No mercy", issue #6 item 12): the player's headlights, the traffic's lamps and the
  // street lights nearest the camera shine in it (render/weather.h setGlints)
  if (outdoors && outdoors->view.roadWater) {
    const double dk = beams->dark();
    std::vector<WeatherRenderer::Glint> glints;
    const Vector3& cam = app.camera->position;
    if (dk > 0.02) {
      const Color warm(0xfff1dc), lamp(0xffd9a0), red(0xff2010);
      if (driving && f.root && (f.low || f.high)) {
        f.root->updateWorldMatrix(true, false);
        const double side = std::max(0.2, def->outline.hw - 0.3);
        for (const double sg : {-1.0, 1.0}) {
          if (def->model == "motorcycle" && sg > 0) break;
          const double sx = def->model == "motorcycle" ? 0 : sg * side;
          glints.push_back({Vector3(sx, f.height, -f.front - 0.05).applyMatrix4(f.root->matrixWorld), warm, (f.high ? 1.6 : 1.1) * dk});
        }
      }
      // the street lights: the nearest four
      for (const Vector3& h : props->lampsNear(cam.x, cam.z, 4, 160)) glints.push_back({h, lamp, 0.9 * props->lampsOn()});
      // the traffic: the nearest cars' lamps that face the camera
      if (traffic) {
        std::vector<std::pair<double, const TrafficCar*>> near;
        for (const TrafficCar* c : traffic->cars) {
          const double d = std::hypot(c->x - cam.x, c->z - cam.z);
          if (d < 200) near.emplace_back(d, c);
        }
        std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [d, c] : near) {
          if (glints.size() + 2 > static_cast<size_t>(WeatherRenderer::GLINTS)) break;
          const double fx = -std::sin(c->yaw), fz = -std::cos(c->yaw);
          const double face = (fx * (cam.x - c->x) + fz * (cam.z - c->z)) / std::max(1.0, d);
          const double half = c->length / 2, sd = c->width / 2 - 0.28;
          const bool front = face > 0;
          const double y = c->y + (front ? 0.66 : 0.88), k = std::abs(face) * dk * (front ? 1.0 : c->braking ? 0.8 : 0.4);
          if (k < 0.02) continue;
          for (const double sg : {-1.0, 1.0}) {
            const double along = front ? half + 0.1 : -(half + 0.08);
            glints.push_back({Vector3(c->x + fx * along - fz * sd * sg, y, c->z + fz * along + fx * sd * sg), front ? warm : red, k});
          }
        }
      }
    }
    outdoors->view.setGlints(glints, dk);
  }
  // --- end 2.2.3 ---
  for (const BeamFault& x : r.faults) rules->note(x.id, x.severity, {}, x.cooldown);
  if (!r.tip.empty() && driving && settings.hudRules && !rules->strict && !(demo && demo->active)) {
    tipText = tr(r.tip, settings.lang);
    tipUntil = time + 5;
  }
}

}  // namespace fs
