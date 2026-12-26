// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7
/**
 * 2.4 (lane r): the Game's reality view – real photographs of where the car is (own files and free
 * imagery services, ui/reality.h).  The original's pieces, by its names: the panel made with its host
 * (game.ts:872), openReality and closeReality (game.ts:3806).  Where else it is wired: onAction and
 * backPressed (game_drive.cpp), openMap (game_map.cpp), ?reality= and drawing the panorama (game_frame.cpp).
 */
#include <cmath>

#include "audio/audio.h"
#include "net/online.h"  // 2.4 (lane p)
#include "game/game.h"
#include "input/input.h"
#include "ui/hud.h"
#include "geo/utm.h"
#include "sim/rules.h"
#include "physics/vehicle/vehicle.h"

namespace fs {

void Game::makeReality() {
  RealityHost host;
  host.settings = &settings;
  host.saveSettings = [this] { saveSettings(settings); };
  host.close = [this] { closeReality(); };
  host.plausible = [this](double lat, double lon) {
    const auto [x, z] = latLonToWorld(lat, lon);
    if (!app.world) return true;
    const auto& m = app.world->json.meta;
    return x > m.minX - 500 && x < m.maxX + 500 && z > m.minZ - 500 && z < m.maxZ + 500;
  };
  host.maxTexture = app.renderer.maxTextureSize();
  host.openAerial = [this] { openMap(true); };
  // 2.4 (lane p): the players' photos on a server (net/online.h) – asked for when the view opens (the Online is made after it)
  host.extraImages = [this](double lat, double lon) -> Task<std::vector<StreetImage>> {
    if (!online) return []() -> Task<std::vector<StreetImage>> { co_return std::vector<StreetImage>{}; }();
    return online->realityImages(lat, lon);
  };
  reality = std::make_unique<RealityPanel>(ui, std::move(host));
}

/** Real photographs of where the car is (own files and free imagery services). */
void Game::openReality() {
  if (state != "drive" && state != "pause") return;
  if (!reality || !vehicle) return;
  state = "reality";
  input->enabled = false;
  audio->suspend();
  hud->hideOverlay();
  hud->setHudVisible(false);
  vehicle->getModelPosition(mpos.data());
  const auto [lat, lon] = worldToLatLon(mpos[0], mpos[2]);
  // yaw: 0 = north, positive = to the left; a compass counts clockwise
  const double heading = std::fmod(std::fmod((-vehicle->yaw * 180) / M_PI, 360.0) + 360, 360.0);
  reality->open({lat, lon, heading, rules ? rules->context.roadName : std::string()});
}

void Game::closeReality() {
  if (state != "reality") return;
  reality->close();
  state = "pause";
  hud->setHudVisible(true);
  hud->showPause();
}

}  // namespace fs
