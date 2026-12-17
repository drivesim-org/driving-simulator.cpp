// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/outdoors.ts @ v1.7.7
#include "game/outdoors.h"

#include <algorithm>
#include <cmath>

#include "game/clock.h"
#include "geo/utm.h"
#include "world/lanes.h"

namespace fs {

namespace {

constexpr double HOUR = 3600000;

}  // namespace

OutdoorsClock outdoorsClock() { return {.real = gameClock.real(), .ms = [] { return gameClock.ms(); }}; }

SeasonSetting seasonShown(const OutdoorsSettings& settings) {
  return settings.season == "real" && settings.weatherFx && !*settings.weatherFx ? "summer" : settings.season;
}

Outdoors::Outdoors(Object3D& scene, const SkyParts* sky, double quality, std::unique_ptr<RealWeather> realIn)
    : real(realIn ? std::move(realIn) : std::make_unique<RealWeather>()), view(quality), season(look.state) {
  scene.add(view.group, tracks.mesh);
  view.attachSky(sky);
  water.attachSky(sky ? sky->dome.get() : nullptr);
}

void Outdoors::patch(Material& material, const SeasonTarget& target) {
  look.patch(material, target);
  if (target == "ground" || target == "paint") view.addWetness(material);
  if (target == "terrain" || target == "far") water.patch(material, target);
}

void Outdoors::update(double dt, const Vector3& camera, const Vector3& place, const OutdoorsSettings& settings, const LaneGraph* lanes, const OutdoorsClock* clockIn) {
  const OutdoorsClock own = clockIn ? OutdoorsClock() : outdoorsClock();
  const OutdoorsClock& clock = clockIn ? *clockIn : own;
  const double ms = clock.ms();
  const std::optional<double> at = clock.real ? std::nullopt : std::optional<double>(ms);
  // the real weather where the vehicle is (asked only when RealWeather allows – cheap to try every frame)
  if (settings.weather == "real" && real->due(at) && std::isfinite(place.x) && std::isfinite(place.z)) {
    const auto [lat, lon] = worldToLatLon(place.x, place.z);
    // (nobody waits for the answer: current() has it once it is there)
    (void)real->request(lat, lon, std::isfinite(place.y) ? std::optional<double>(place.y) : std::nullopt, at);
  }
  WeatherPtr w = weatherFor(settings.weather, real.get(), at);
  const SeasonSetting seasonSet = seasonShown(settings);
  const double hour = std::floor(ms / HOUR);
  if (w != weather || hour != hour_ || settings.weather != weatherSetting_ || seasonSet != seasonSetting_) {
    const bool switched = settings.weather != weatherSetting_ || seasonSet != seasonSetting_;
    weather = w;
    hour_ = hour;
    weatherSetting_ = settings.weather;
    seasonSetting_ = seasonSet;
    season = seasonFor(seasonSet, w.get(), ms);
    look.set(season);
    grip = gripFactor(*w, season.roadSnow);
    tracks.amount = season.roadSnow;
    setWeatherNow(w, season.snow);
    // a setting changed: show it at once rather than fading over
    if (switched) view.jump();
  }
  view.update(camera, dt, *w);
  // Feed live weather wind force / drift direction & rain/sediment clarity into Sierra Water.
  {
    struct Wind2 { double x = 0.0, z = 0.0; } wv;
    windVector(*w, wv);
    double len = std::hypot(wv.x, wv.z);
    double dirX = 0.72, dirZ = -0.69;
    if (len > 1e-4) {
      dirX = wv.x / len;
      dirZ = wv.z / len;
    }
    // Map mean 10 m wind (m/s) to Sierra wind force [0.35 calm .. 2.0 gale]: 2.5 m/s -> 0.64, 13 m/s -> 1.85.
    const double windForce = std::clamp(0.35 + std::max(0.0, w->wind) * 0.115, 0.35, 2.0);
    const bool precipitating = w->kind == "rain" || w->kind == "storm" || w->kind == "drizzle" || w->kind == "snow";
    const double rainMud = precipitating && w->kind != "snow" ? w->intensity : 0.0;
    const double snowMud = w->kind == "snow" ? w->intensity : 0.0;
    const double clarity = std::clamp(1.20 - 0.26 * std::max(0.0, w->wet) - 0.38 * rainMud - 0.14 * snowMud, 0.55, 1.35);
    water.setEnvironment(windForce, clarity, dirX, dirZ);
  }
  water.update(dt);
  if (lanes) tracks.update(camera.x, camera.z, lanes->lanes, &lanes->connectors);
}

void Outdoors::dispose() {
  view.dispose();
  tracks.dispose();
  setWeatherNow(CLEAR_WEATHER());
}

}  // namespace fs
