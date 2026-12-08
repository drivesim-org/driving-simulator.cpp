// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7 (makeOnline, netSelf – lane m of 2.4)
/**
 * The game's side of the server (net/online.h): the Online it holds, told what it needs of the
 * game – the scene and the collider for the other players' vehicles, the HUD for its lines and
 * panels, where the player is, the map's build – and the own vehicle as the others are to see it.
 */
#include <cmath>

#include "game/faultlog.h"
#include "game/game.h"
#include "game/onfoot.h"
#include "game/settings.h"
#include "i18n/index.h"
#include "input/input.h"
#include "net/online.h"
#include "render/plane.h"
#include "sim/flight.h"
#include "sim/tramdrive.h"
#include "sim/vehicle/vehicle.h"
#include "ui/bigmap.h"
#include "ui/hud.h"
#include "ui/maplayers.h"
#include "world/world.h"

namespace fs {

void Game::makeOnline() {
  net::OnlineHost h;
  h.settings = &settings;
  h.scene = app.scene;
  h.collider = collider.get();
  h.show = [this](const dom::El& node) { hud->showPanel(node); };
  h.message = [this](const std::string& text, const std::string& sub) { hud->message(text, sub); };
  h.where = [this]() -> std::optional<net::OnlineHost::Where> {
    if (!vehicle || state == "menu" || state == "loading") return std::nullopt;
    return net::OnlineHost::Where{mpos[0], mpos[2], vehicle->yaw};
  };
  h.mapStamp = [this] {
    if (!app.world) return std::string();
    const auto& m = app.world->json.meta;
    return m.generated + (m.patched.empty() ? "" : "+" + m.patched);
  };
  h.settingsChanged = [this] {
    [](Game* self) -> Task<void> {
      co_await loadLang(self->settings.lang);
      self->applySettings();
    }(this)
        .detach();
  };
  h.faultsChanged = [this] {
    const FaultLog fresh;
    faultLog->entries = fresh.entries;
  };
  h.goNear = [this](double x, double z) {
    if (state != "pause" || lesson || crane || forklift || tram || aircraft) return false;
    const std::optional<SpawnJson> sp = roadSpot(x, z, "", 120);
    if (!sp) return false;
    teleportSpot(*sp);
    return true;
  };
  // --- 2.4 (lane p): the players' photos – the viewer over the game, a place picked on the map ---
  h.ui = ui;
  h.maxTexture = app.renderer.maxTextureSize();
  h.pickOnMap = [this](std::function<void(double x, double z)> done) {
    openMap();
    if (state != "map") return;
    extraLayers.pick = [this, done](double x, double z) {
      // (v24-fix3: what is needed is taken out of the closure first – clearing extraLayers.pick destroys this
      //  very closure, and with it `this` and `done`; from the main menu closeMap() then builds the menu
      //  anew in the freed memory and the wasm build fell over: "memory access out of bounds")
      Game* self = this;
      const std::function<void(double, double)> then = done;
      extraLayers.pick = nullptr;
      self->closeMap();
      then(x, z);
    };
    hud->message(tr("net.pickPlace", settings.lang), "");
  };
  // (a panorama is drawn on the 3D canvas under the page: the big map over it steps aside meanwhile)
  h.cover = [this](bool on) {
    if (bigMap) bigMap->setHidden(on);
  };
  h.photosChanged = [this] {
    if (state == "map" && bigMap && bigMap->isOpen()) bigMap->photosCame();
  };
  // --- end lane p ---
  online = std::make_unique<net::Online>(std::move(h));
  net::Online* on = online.get();
  hud->onAccount = [on](std::function<void()> back) { on->account(std::move(back)); };
  hud->onTogether = [this, on] { on->together([this] { hud->showPause(); }); };
}

bool Game::netSelf(net::Snapshot& out) {
  if (!online || !online->session || state == "menu" || state == "loading" || state == "theory") return false;
  const double now = plat::nowMs();
  out = net::Snapshot();
  out.time = now;
  if (walker && (def->kind == "pedestrian" || walkerAway())) {
    const OnFoot& wk = *walker;
    out.kind = "pedestrian";
    out.x = wk.x;
    out.y = wk.y;
    out.z = wk.z;
    out.yaw = wk.yaw;
    out.speed = wk.speed;
    out.walker = true;
    out.walkKnown = true;
    out.walk = wk.distance;
    out.moving = wk.speed > 0.2;
    return true;
  }
  if (!vehicle) return false;
  // (the aeroplane's model is kept beside the road vehicles': as the frame draws it)
  Object3D& root = def->model == "plane" && planeModel ? static_cast<Object3D&>(*planeModel->root) : static_cast<Object3D&>(*model().root);
  Euler e;
  e.setFromQuaternion(root.quaternion, Euler::YXZ);
  const CarVisualState& s = visual;
  out.kind = def->kind;
  out.x = root.position.x;
  out.y = root.position.y;
  out.z = root.position.z;
  out.yaw = e.y;
  out.pitch = e.x;
  out.roll = e.z;
  out.speed = tram ? tram->speed() : aircraft ? aircraft->ias() : vehicle->speed;
  out.steer = s.wheelSteer.empty() ? 0 : s.wheelSteer[0];
  out.lights = (s.lowBeam ? net::LIGHT_LOW : 0) | (s.highBeam ? net::LIGHT_HIGH : 0) | (s.hazard ? net::LIGHT_HAZARD : 0) | (s.reversing ? net::LIGHT_REVERSE : 0);
  out.signal = s.indicator < 0 ? -1 : s.indicator > 0 ? 1 : 0;
  out.brake = s.braking;
  out.horn = input->c.horn;
  return true;
}

}  // namespace fs
