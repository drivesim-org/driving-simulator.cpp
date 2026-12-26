// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7 (makeOnline, netSelf – lane m of 2.4)
/**
 * The game's side of the server (net/online.h): the Online it holds, told what it needs of the
 * game – the scene and the collider for the other players' vehicles, the HUD for its lines and
 * panels, where the player is, the map's build – and the own vehicle as the others are to see it.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "core/js.h"
#include "game/faultlog.h"
#include "game/mapreports.h"  // G4
#include "game/game.h"
#include "game/game_openables.h"  // (2.6 lane g)
#include "game/onfoot.h"
#include "game/settings.h"
#include "i18n/index.h"
#include "input/input.h"
#include "net/online.h"
#include "net/patchreview.h"  // (2.6 lane x)
#include "patch/apply.h"  // (2.6 lane x)
#include "world/loader.h"  // (2.6 lane x)
#include "patch/store_upload.h"  // G4
#include "ui/patchqueue.h"  // G4
#include "render/plane.h"
#include "physics/flight.h"
#include "sim/tramdrive.h"
#include "sim/vehicle/tuning.h"
#include "physics/vehicle/vehicle.h"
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
    if ((state != "drive" && state != "pause") || lesson || crane || forklift || tram || aircraft) return false;
    const std::optional<SpawnJson> sp = roadSpot(x, z, "", 120);
    if (!sp) return false;
    if (state == "pause") {
      teleportSpot(*sp);
      return true;
    }
    // state == "drive": jump straight to the friend without pausing (teleportSpot only accepts pause/map)
    if (walker) leaveWalk();
    const std::optional<Spot> spot = freeSpot(sp->x, sp->z, sp->yaw, 0);
    if (!spot || !std::isfinite(spot->y)) return false;
    putOnRoad(*spot);
    path->breakLine();
    camSnap = true;
    const std::array<double, 2> at = focus();
    if (app.tiles) app.tiles->update(at[0], at[1]);
    return true;
  };
  h.onlineActive = [this](bool active) {
    if (hud) hud->setOnlineActive(active);
  };
  h.remoteChanged = [this] {
    if (bigMap && bigMap->isOpen()) bigMap->photosCame();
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
  // --- G4 (2.5): the review queue's "Look on the map", and the copy gone once decided ---
  h.reviewPatch = [this](const std::string& region, const Bytes& file, bool hasBox, double x, double z) { return reviewPatch(region, file, hasBox, x, z); };
  h.reviewDone = [this](const std::string& id) { reviewDone(id); };
  // --- 2.6 lane x: the report of this game's applier on a patch looked at here; where the player is ---
  h.reviewReportOf = [this](const std::string& id) -> std::optional<net::OnlineHost::ReviewReport> {
    const patch::Loaded* l = app.patches ? app.patches->byId(id) : nullptr;
    if (!l || !app.map || state == "menu" || state == "loading") return std::nullopt;
    return net::OnlineHost::ReviewReport{app.map->world.json.meta.generated, net::reportOf(*l)};
  };
  h.reviewPlace = [this]() -> std::optional<net::OnlineHost::ReviewPlace> {
    if (!app.map || !vehicle || state == "menu" || state == "loading") return std::nullopt;
    const std::array<double, 2> at = focus();
    return net::OnlineHost::ReviewPlace{app.regionId, at[0], at[1]};
  };
  // --- 2.6 lane x: end ---
  h.patchQueue = [this](std::function<void()> back) {
    if (online) net::showPatchQueue(*online, std::move(back));
  };
  // the credits in "About": who changed what of this map, as far as the official map has taken it
  hud->aboutCredits = [this](dom::El into) {
    const std::string server = mapReportServer(settings.server);
    if (server.empty()) return;
    [](Game* self, dom::El box, std::string server, std::string region) -> Task<void> {
      const std::optional<std::vector<patch::AppliedPatch>> list = co_await patch::appliedPatches(server, region);
      if (!list || list->empty()) co_return;
      const std::string& lang = self->settings.lang;
      box.append(dom::el("h2", "", tr("about.edits", lang)), dom::el("p", "", tr("about.editsText", lang)));
      const dom::El ul = dom::el("ul", "about-edits-list");
      for (const patch::Credit& c : patch::credits(*list))
        ul.append(dom::el("li", "", tr("about.editsBy", lang, {{"name", c.name.empty() ? tr("about.editsNoName", lang) : c.name}, {"what", join(c.titles, ", ")}})));
      box.append(ul);
    }(this, into, server, app.regionId)
        .detach();
  };
  // --- end G4 ---
  online = std::make_unique<net::Online>(std::move(h));
  net::Online* on = online.get();
  // --- 2.6 lane g: a door another player opened or shut (game_openables.h) & 3.0.0 online racing sync ---
  on->onEvent = [this](const std::string& id, const std::string& kind, const Json& data) {
    openablesHeard(*this, kind, data);
    if (kind == "race" && racing && racing->active) {
      std::string rname = id;
      if (online && online->session) {
        for (const auto& [pid, pl] : online->session->players)
          if (pid == id) { rname = pl.name; break; }
      }
      racing->onNetEvent(id, rname, data);
    }
  };
  // --- 2.6 lane g: end ---
  // --- 2.6.x lane editor: who joins later is told the doors' state ---
  on->onJoin = [this](const std::string& id) { openablesJoined(*this, id); };
  // --- 2.6.x lane editor: end ---
  hud->onAccount = [on](std::function<void()> back) { on->account(std::move(back)); };
  hud->onTogether = [this, on] { on->together([this] { hud->showPause(); }); };
  hud->onOnlineEmote = [on](const std::string& text) { on->sendEmote(text); };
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
  // 3.0.0: real paint colour, chosen car model body, tuning, drift smoke intensity & race telemetry
  const TuningSpec ts = TuningSpec::parse(settings.tuning);
  int paintHex = 0xc8ccd2;
  if (const PlayerCar* pc = playerCar(); pc && pc->exterior.paint) {
    paintHex = static_cast<int>(pc->exterior.paint->color.getHex() & 0xffffffu);
  }
  if (ts.paint >= 0) paintHex = ts.paint & 0xffffff;
  {
    char hex[8];
    std::snprintf(hex, sizeof hex, "#%06x", paintHex);
    out.paint = hex;
  }
  const std::string bodyId = !settings.carModel.empty() ? settings.carModel : (def ? def->body : std::string());
  // Drift/burnout smoke intensity (0..1): racing drift telemetry, rear wheel skid, lateral slip angle.
  double drift = 0.0;
  if (racing && racing->active) drift = std::max(drift, std::clamp(racing->drift.smokeIntensity, 0.0, 1.0));
  if (vehicle && def && def->kind != "pedestrian") {
    double wheelSkid = 0.0;
    const size_t nw = vehicle->wheels.size();
    if (nw >= 4) {
      wheelSkid = std::max(wheelSkid, std::clamp(vehicle->wheels[2].skid, 0.0, 1.0));
      wheelSkid = std::max(wheelSkid, std::clamp(vehicle->wheels[3].skid, 0.0, 1.0));
    } else if (nw > 0) {
      wheelSkid = std::max(wheelSkid, std::clamp(vehicle->wheels.back().skid, 0.0, 1.0));
    }
    const double spd = std::abs(vehicle->speed);
    const double fwdX = -std::sin(vehicle->yaw), fwdZ = -std::cos(vehicle->yaw);
    const double rgtX = std::cos(vehicle->yaw), rgtZ = -std::sin(vehicle->yaw);
    const double vLong = vehicle->vel[0] * fwdX + vehicle->vel[2] * fwdZ;
    const double vLat = vehicle->vel[0] * rgtX + vehicle->vel[2] * rgtZ;
    const double slipDeg = std::atan2(std::abs(vLat), std::max(0.5, std::abs(vLong))) * 180.0 / M_PI;
    const double slip = spd > 2.5 ? std::clamp((slipDeg - 7.0) / 24.0, 0.0, 1.0) * std::clamp(spd / 10.0, 0.0, 1.0) : 0.0;
    drift = std::max({drift, wheelSkid, slip});
  }
  drift = std::clamp(drift, 0.0, 1.0);
  const bool raceOn = racing && racing->active;
  if (!settings.tuning.empty() || !bodyId.empty() || drift > 0.01 || raceOn) {
    Json extra = Json::makeObject();
    if (!settings.tuning.empty()) extra.set("tuning", Json(settings.tuning));
    if (!bodyId.empty() && def && def->model == "car") extra.set("body", Json(bodyId));
    if (drift > 0.01) extra.set("drift", Json(drift));
    if (raceOn) {
      extra.set("raceLap", Json(static_cast<double>(racing->playerLap)));
      extra.set("raceS", Json(racing->playerS));
      extra.set("driftPts", Json(racing->drift.totalScore));
    }
    out.more = std::move(extra);
  }
  // Sync remote players' snapshots into the live racing leaderboard
  if (racing && racing->active && online && online->session) {
    for (const auto& [pid, pl] : online->session->players) {
      if (const net::Snapshot* ls = pl.track.latest()) racing->onRemoteSnapshot(pid, pl.name, ls->more);
    }
  }
  return true;
}

}  // namespace fs
