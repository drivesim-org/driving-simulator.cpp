// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7 (the lesson, frame, updateVisuals, updateCamera – game.ts:5187, 6272 … 7512)
#include <algorithm>
#include <cmath>

#include "world/newmap.h"  // (2.5, lane nm)
#include "audio/audio.h"
#include "audio/profiles.h"
#include "audio/siren.h"
#include "audio/speech.h"
#include "core/geom.h"
#include "core/js.h"
#include "core/threadpool.h"
#include "game/game_openables.h"
#include "game/game_placedpeds.h"  // (2.6 lane g)
#include "game/game_placedvehs.h"  // (3.0.0 Pillar 2)
#include "game/address.h"
#include "game/arcadedrive.h"
#include "game/clock.h"
#include "game/craneplay.h"
#include "game/cockpit.h"
#include "game/faultlog.h"
#include "engine/flycam.h"
#include "game/forkliftplay.h"
#include "game/beamplay.h"
#include "game/c26.h"
#include "game/game.h"
#include "game/crashinspector.h"
#include "platform/perflog.h"
#include "engine/debugdraw.h"
#include "ui/crashinspector.h"
#include "ui/devtools.h"
#include "game/railedit.h"  // (2.4, lane t)
#include "net/online.h"
#include "world/fuelprices.h"
#include "render/forklift.h"
#include "game/outdoors.h"
#include "game/weather.h"
#include "render/trams.h"
#include "game/nav.h"
#include "game/routeextra.h"
#include "game/routepresets.h"
#include "game/theorymode.h"
#include "game/track.h"
#include "game/yardtask.h"
#include "i18n/index.h"
#include "i18n/lessonwords.h"
#include "platform/geolocation.h"
#include "input/input.h"
#include "platform/frame.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "render/actors.h"
#include "engine/skidmarks.h"
#include "render/cabincrew.h"
#include "render/crane.h"
#include "render/drivetrainview.h"
#include "render/far.h"
#include "render/semiautoguide.h"
#include "sim/semiauto.h"
#include "render/grass.h"
#include "render/landmarks.h"
#include "engine/mirrors.h"
#include "render/pedlights.h"
#include "render/plane.h"
#include "render/props.h"
#include "render/levelcrossings.h"
#include "render/borderkpp.h"
#include "sim/borderkpp.h"
#include "render/roadworks.h"
#include "render/yard.h"
#include "reality/testpano.h"  // 2.4 (lane r)
#include "geo/utm.h"
#include "render/signs.h"
#include "render/truck.h"
#include "render/transit.h"
#include "world/stops.h"   // [issue 3 lane]
#include "render/wildlife.h"
#include "render/windscreen.h"
#include "sim/autodriver.h"
#include "sim/autopilot.h"
#include "physics/flight.h"
#include "sim/nvv_live.h"
#include "physics/collision.h"
#include "sim/follow.h"
#include "sim/ground.h"
#include "sim/country_rules.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "physics/trailer.h"
#include "sim/vehicle/fleet.h"
#include "physics/vehicle/index.h"
#include "ui/arcade.h"
#include "ui/bigmap.h"
#include "ui/healthpanel.h"
#include "ui/hud.h"
#include "ui/pathdraw.h"
#include "ui/screentap.h"
#include "input/tiltsteer.h"
#include "game/spawncar.h"
#include "game/startat.h"
#include "ui/hud_parts.h"
#include "world/regions.h"
#include "platform/intl.h"
#include "input/touchstick.h"
#include "ui/worldtap.h"
#include "world/buslines.h"
#include "world/lanes.h"
#include "world/netindex.h"
#include "world/pedlights.h"
#include "world/routegraph.h"
#include "world/types.h"

namespace fs {

/** Each picture: the stick on the screen, the button offered after a tap on the picture, the keys of the flying camera. */
void Game::footFlyFrame() {
  App& app = this->app;
  if (!touchStick) touchStick = std::make_unique<TouchStick>(ui, *input, [this](const std::string& k) { return tr(k, settings.lang); });
  if (!worldTap) {
    WorldTapHost host;
    host.canvas = app.canvas;
    host.camera = app.camera;
    host.ui = ui;
    host.heightAt = [this](double x, double z) { return this->app.tiles->heightAt(x, z); };
    host.allowed = [this] { return canTeleport(); };
    host.canDrive = [this] { return canDrive(); };
    host.claimed = [this](double cx, double cy, bool down) {
      if (plateEditorOpen()) return true;
      // (2.1.2: while a map problem's spot is being marked, a tap is that)
      if (mapReportPick && mapReportPick->active()) return true;
      // (2.2: in the world editor the picture is the editor's)
      if (state == "edit") return true;
      return down ? spawnCars && spawnCars->picking : (screenTap && screenTap->covers(cx, cy)) || (spawnCars && spawnCars->claims(cx, cy));
    };
    // (2.1.3, issue #2 item 10: a road sign in the picture – what it means)
    host.picked = [this](double ox, double oy, double oz, double dx, double dy, double dz) {
      if (plateEditorOpen()) return true;
      if (state != "drive") return false;
      // --- 2.6 lane g --- (a garage, a gate, a door on a wall: a tap opens or shuts it – game/game_openables.h)
      if (openablesTap(*this, ox, oy, oz, dx, dy, dz)) return true;
      // --- 2.6 lane g: end ---
      // (v223/b, issue #6 item 8: with where its post stands – the card leads to the big map there)
      const std::optional<SignHit> hit = signPostAlong(ox, oy, oz, dx, dy, dz);
      if (hit) {
        showSignInfo(hit->code, std::array<double, 2>{hit->x, hit->z}).detach();
        return true;
      }
      // 3.1.3: Clicking/tapping any 3D tree opens the live global tree-height adjuster (optional, ON by default).
      if (settings.clickTreeHeight && props && props->pickTreeAlong(ox, oy, oz, dx, dy, dz)) {
        openTreeHeightPopup();
        return true;
      }
      return false;
    };
    host.tapped = [this](const GroundPoint& p) { tapToWalk(p.x, p.z); };
    host.teleport = [this](const GroundPoint& p, double yaw) { teleportHere(p.x, p.y, p.z, yaw); };
    host.drive = [this](const GroundPoint& p) { driveHere(p.x, p.z); };
    host.canEdit = [this] { return canEdit(); };
    host.edit = [this](double cx, double cy, const GroundPoint& p) { editAt(cx, cy, p.x, p.y, p.z); };
    host.t = [this](const std::string& k) { return tr(k, settings.lang); };
    worldTap = std::make_unique<WorldTap>(std::move(host));
  }
  const bool flying = flyFree();
  input->flyCam = flying;
  // (watching with the free camera: the keys fly it – they are no touch of the watched vehicle's controls)
  input->camKeys = state == "drive" && watcher && watcher->view == "free";
  // 3.0.0: Free Mouse-Look – active only during gameplay when no menu, overlay, editor, or modal panel is open
  const bool uiOpen = state != "drive" || (hud && (hud->menuOpen() || hud->layout.arranging())) ||
                      plateEditorOpen() || (healthPanel && healthPanel->isOpen()) || (bigMap && bigMap->isOpen()) ||
                      (mapReportPick && mapReportPick->active()) || (spawnCars && spawnCars->picking);
  input->setFreeMouseLook(settings.freeMouseLook, !uiOpen);
  // (the free camera begins anew – where the camera is – each time it is chosen)
  if (cameraMode != "free") fly->ready = false;
  const OnFoot* w = walker.get();
  const bool touch = inputMode == "touch" && state == "drive";
  const bool walking = w && doorT < 0 && !footRiding() && walkModeOf(settings.walkControls, true) != "tank";
  if (!w) walkCtl.cancel();
  touchStick->frame(touch ? (walking ? StickUse("walk") : flying ? StickUse("fly") : std::nullopt) : std::nullopt);
  worldTap->frame();
  tileVersionsFrame();  // 2.4 (lane p)
}

/** The pedestrian lights of the roads that are loaded: their heads, and their poles in the way of whoever moves. */
void Game::buildPedLights() {
  pedPoles = fs::pedPoles(*app.world);
  pedHeads->rebuild(pedPoles);
  std::vector<double> discs;
  for (const PedPole& p : pedPoles) discs.insert(discs.end(), {p.x, p.y, p.z, 0.07});
  collider->remove("pedlights");
  collider->add({.key = "pedlights", .rings = nullptr, .ringCounts = nullptr, .ringSkip = nullptr, .segments = nullptr, .discs = discs});
  if (destructibles) destructibles->syncPedLights(pedPoles);
}

/**
 * What the instructor says about lights that are not the usual three
 * lamps – with the rule help on, and not in the test: the lights of the
 * junction ahead are out of order (the signs count), and the green arrow
 * beside a red light is lit (whoever turns right may go).
 */
void Game::signalTips(double dt) {
  const std::optional<RuleContext::Junction>& j = rules->context.junction;
  if (!j || !settings.hudRules || rules->strict || (demo && demo->active) || time < tipUntil) {
    atArrow = 0;
    return;
  }
  const std::string& lang = settings.lang;
  if (j->dark && j->dist < 70) {
    Lane* lane = currentLane();
    Node* node = lane ? lane->to : nullptr;
    if (node && node != toldDark) {
      toldDark = node;
      tipText = tr(j->ctrl == CTRL_RBL ? "tipLightsOutRbl" : "tipLightsOut", lang);
      tipUntil = time + 6;
    }
  }
  // standing at the line on red while the arrow is lit: say so after a moment (once per stop)
  if (j->arrow == SIG_GREEN && j->signal != SIG_GREEN && j->dist < 8 && std::abs(vehicle->speed) < 0.3) {
    const double before = atArrow;
    atArrow += dt;
    if (before < 1.2 && atArrow >= 1.2) {
      tipText = tr("tipArrow", lang);
      tipUntil = time + 5;
    }
  } else atArrow = 0;
}

double Game::laneFront() { return rules->laneFront(); }

void Game::updateLesson(double dt, PlayerState& p) {
  const LessonDef* l = lesson;
  Lane* lane = currentLane();
  Vehicle& v = *vehicle;
  const std::string& lang = settings.lang;
  if (!l) return;
  if (l->kind == "bus") {
    updateBusLine(dt);
    return;
  }
  if (l->kind == "basics") {
    Controls& c = input->c;
    const bool automatic = v.spec.transmission == "automatic";
    const std::vector<std::pair<std::string, std::function<bool()>>> steps = {
        {"basics.belt", [&] { return c.seatbelt; }},
        {automatic ? "basics.startAuto" : "basics.startManual", [&] { return v.engineRunning; }},
        {automatic ? "basics.gearAuto" : "basics.gearManual", [&] { return automatic ? c.gear == 1 : v.gear == 1; }},
        {"basics.handbrake", [&] { return c.handbrake < 0.5; }},
        {"basics.pullAway", [&] { return v.speed * 3.6 > 15; }},
        {automatic ? "basics.accelAuto" : "basics.accelManual", [&] { return v.speed * 3.6 > 30 && (automatic || v.gear >= 2); }},
        {"basics.brake", [&] { return std::abs(v.speed) < 0.1; }},
        {"basics.reverse", [&] { return v.speed < -1; }},
        {"basics.stop", [&] { return std::abs(v.speed) < 0.1 && c.handbrake > 0.5; }},
    };
    const int n = static_cast<int>(steps.size());
    if (basicsStep < n && steps[basicsStep].second()) {
      basicsStep++;
      audio->click("chime");
    }
    if (basicsStep >= n) {
      finish();
      return;
    }
    lessonLine = std::to_string(basicsStep + 1) + "/" + std::to_string(n) + " · " + tr(steps[basicsStep].first, lang);
    return;
  }
  // routed lessons and the exam
  if (!lane) return;
  if (homeEdge < 0) homeEdge = lane->edge->id;
  if (!nav->busy()) {
    // (the road network comes in pieces: a destination is looked for once the roads all around are there)
    if (!app.map->ready(p.x, p.z)) return;
    // (`l.targets[this.targetIdx]` of a lesson without destinations is no type at all: nothing is found for it)
    const TargetType type = targetIdx < static_cast<int>(l->targets.size()) ? l->targets[targetIdx] : TargetType();
    Edge* home = app.world->edges[homeEdge];
    // (the first destination of a lesson in a real place: the road behind that place – game/lessonplaces.ts)
    // --- 2.5, G1: a step "route:<id>" – a set route (an exam route) driven from here through its places ---
    if (type.rfind("route:", 0) == 0) {
      const RoutePreset* preset = routePreset(type.substr(6));
      RouteGraph* g = preset ? routeGraphNow() : nullptr;
      if (preset && !g && !netGaveUp) {
        wantNet();
        return;
      }
      const std::optional<PresetPlan> plan = g ? (netIndex ? planPreset(*g, wayOf(*lane), *preset, netIndex->main) : planPreset(*g, wayOf(*lane), *preset)) : std::nullopt;
      if (plan) {
        nav->net = g;
        nav->setWays(plan->ways, *lane, true);
        hudRouteLanes = nav->routeLanes;
        hud->routeLanes = *nav->routeLanes;
        return;
      }
      // (the route cannot be driven from here: the next step)
      hud->message(tr("routes.none", lang));
      targetIdx++;
      if (targetIdx >= static_cast<int>(l->targets.size())) finish();
      return;
    }
    // --- 2.5, G1: end ---
    Edge* placed = placeGoal;
    placeGoal = nullptr;
    Edge* goal = placed ? placed : type == "home" && !home ? nullptr : findTarget(*app.world, *lanes, type, p.x, p.z, *lane, home, visited);
    // The way home, or to a motorway, can lead through parts of the map that are not loaded:
    // then it is found in the roads of the whole map and followed like a planned drive.
    if (app.map->pieces && (type == "home" || type == "motorway") && !(goal && nav->setGoal(goal, lane))) {
      nav->clear();
      goal = nullptr;
      RouteGraph* g = routeGraphNow();
      if (!g) {
        // (2.0: the roads of the whole map could not be read at all: a free drive, as when no destination is found)
        if (netGaveUp) {
          lesson = nullptr;
          hud->canTeleport = true;
          hud->message(tr("lessonNoRoute", lang));
          return;
        }
        // (the roads of the whole map are still being read)
        wantNet();
        return;
      }
      const std::optional<std::vector<int>> ways =
          type == "home" ? (homeEdge == lane->edge->id ? std::optional<std::vector<int>>(std::vector<int>()) : quickestToEdge(*g, wayOf(*lane), homeEdge)) : waysToMotorway(*g, *lane, p.x, p.z);
      if (ways) {
        nav->net = g;
        nav->setWays(*ways, *lane, false);
        hudRouteLanes = nav->routeLanes;
        hud->routeLanes = *nav->routeLanes;
        return;
      }
    }
    if (!goal) {
      // nothing suitable in reach: skip this part
      targetIdx++;
      if (targetIdx >= static_cast<int>(l->targets.size())) {
        if (visited.empty() && time - startTime < 20) {
          // not a single destination from this starting point: drive freely instead of ending at once
          lesson = nullptr;
          hud->canTeleport = true;
          hud->message(tr("lessonNoRoute", lang));
        } else finish();
      }
      return;
    }
    visited.insert(goal);
    nav->setGoal(goal, lane);
    // (2.0: the route is not marked as seen here – the check below then sets the roads the rules allow for it too;
    //  1.7.7 set them only when the route changed later, so a new target's own roads counted as forbidden)
    hud->routeLanes = *nav->routeLanes;
  }
  const NavHint& h = nav->update(dt, lane, laneFront(), p.x, p.z);
  if (hudRouteLanes != nav->routeLanes) {
    hudRouteLanes = nav->routeLanes;
    hud->routeLanes = *nav->routeLanes;
    allowedEdges.clear();
    for (const Lane* rl : *nav->routeLanes) allowedEdges.insert(rl->edge);
    rules->allowed = &allowedEdges;
  }
  if (h.done) {
    targetIdx++;
    nav->clear();
    audio->click("chime");
    if (targetIdx >= static_cast<int>(l->targets.size())) finish();
  }
  lessonLine = lessonTitle(l->id, lang) + " · " + std::to_string(targetIdx + 1) + "/" + std::to_string(l->targets.size());
}

// ------------------------------------------------------------------ frame
void Game::frame(double now) {
  railTrace("frame: begins");  // (2.4, lane t)
  // (the port's, 2.1.3 – issue #2 item 2: "after the driving test the 3D picture stopped in the main menu, the HUD went
  //  on". 1.7.7 asks for the next picture at the end of a frame: whatever throws in one ends the loop of pictures for
  //  good – in the browser an uncaught exception leaves the page's buttons working and the picture standing. The next
  //  picture is asked for first now, and a frame that fails is said in the console (once for each kind of failure)
  //  instead of ending all that follow.)
  if (looping) plat::requestAnimationFrame([this](double t) { frame(t); });
  try {
    frameStep(now);
  } catch (const std::exception& e) {
    frameFailures++;
    const std::string why = std::string(e.what()) + " (state " + state + ")";
    if (frameFailed.insert(why).second) plat::error("[frame] a picture failed: " + why);
  }
}

void Game::frameStep(double now) {
  // --- 2.6 lane c: while a movie renders, each picture is exactly one step of its frame rate on (game_movie.cpp) ---
  if (c26 && c26->movie.on) {
    bool wait = false;
    now = movieFrameTime(*this, now, wait);
    if (wait) return;
  }
  // --- end 2.6 lane c ---
  const double tFrame = plat::nowMs();
  // (never backwards: the time stamp of a frame that was held up by a long task can lie before
  // the moment the clock was last read, and a clock running backwards freezes everything timed)
  const double dt = std::min(0.1, std::max(0.0, (now - last) / 1000));
  last = now;
  time += dt;
  if (cameraModeChangeCooldown > 0) cameraModeChangeCooldown = std::max(0.0, cameraModeChangeCooldown - dt);
  frames++;
  // (a watcher that ended in its own step is let go now)
  watchGone = nullptr;
  // 3.0.2: keep live NVV real-time transit synchronized in real-clock mode (also while in menu or map)
  if (nvvLive && app.world) nvvLive->tick(gameNow(), gameClock.real(), app.world->json.meta);
  // 3.0.3: advance real-world GPS navigator & high-rate 3D IMU telemetry tracker
  if (gpsNav && gpsNav->active()) gpsNav->step(dt);
  // 3.0.0: Pause 3D world updates & rendering while fullscreen menus (Settings, What's New, Pause, Map, etc.)
  // are open (configurable via settings.pause3dInMenus, default ON). Stage/Carousel 3D previews (.overlay.clear),
  // loading/placing, theory lessons, 360 reality panoramas, and offline movie recording remain active.
  const bool movieRecording = c26 && c26->movie.on;
  const bool bootReady = ready || (state != "menu" && state != "loading" && state != "placing");
  const bool pause3dMenu = settings.pause3dInMenus && !movieRecording && bootReady &&
                           state != "loading" && state != "placing" && state != "theory" && state != "reality" &&
                           (state == "map" || (hud && hud->opaqueOverlayOpen()));
  // pictures a second, for whoever asked for the display (twice a second, from the clock of the pictures)
  fpsFrames++;
  if (now - fpsSince >= 500) {
    // (the world's moment, when the arcade mode set another one or runs the time faster – and the sun of it)
    // (2.1.3: wired – issue #2 item 6)
    hud->setClock(gameClock.real() || state != "drive" ? std::nullopt : std::optional<std::string>(clockBadge(gameClock.ms(), gameClock.rate(), localeOf(settings.lang))));
    if (!pause3dMenu) updateSun();
    // (the triangles drawn in the picture beside it: issue #4 item 4)
    const bool showDriveFps = fpsSince > 0 && state == "drive" && !pause3dMenu;
    hud->setFps(showDriveFps ? (fpsFrames * 1000) / (now - fpsSince) : -1,
                showDriveFps ? static_cast<double>(this->app.renderer.info.frameTriangles()) : -1);   // (2.6 lane perf: the mirrors' too)
    if (state == "drive" && !pause3dMenu && vehicle) syncCountryAt(mpos[0], mpos[2], true);
    fpsSince = now;
    fpsFrames = 0;
  }
  App& app = this->app;
  // 3.0.0: enforce effective pixelCap limit (1.0 on high presets and below)
  {
    const double wantPixelCap = effectivePixelCap(settings);
    if (std::abs(app.pixelRatioCap - wantPixelCap) > 1e-6) {
      app.pixelRatioCap = wantPixelCap;
      app.resize();
    }
  }
  TileManager& tiles = *app.tiles;
  if (spawnCars && !pause3dMenu) spawnCars->frame();
  if (!pause3dMenu) footFlyFrame();
  else if (input) input->setFreeMouseLook(settings.freeMouseLook, false);
  if (!pause3dMenu) {
    openablesFrame(*this, dt);  // (2.6 lane g: the doors move on; in a replay they stand as they did)
    placedPedsFrame(*this, dt, now);  // (2.8.0: placed posed / periodic / zone / timeline pedestrians)
    placedVehsFrame(*this, dt, now);  // (3.0.0: placed vehicles with openable doors & cargo)
  }

  // the road network around where things happen (it may come in pieces), and the signal heads of what is loaded
  std::map<std::string, std::pair<int, int>> devByName;
  if (pause3dMenu) {
    // 3.1.3: Keep tram lines & schedules wired while on the map so trams appear as fast as buses.
    updateLines();
    // Keep multiplayer session alive and allow 360 photo viewer inside BigMap while 3D world rendering is paused.
    if (online) {
      online->frame(dt, nullptr);
      if (state == "map") online->renderViewer(app.renderer, app.canvas);
    }
  } else {
  if (state == "placing") {
    app.map->update(spawn->x, spawn->z, 55);
    if (app.mapSource && app.mapSource->isSeamless()) app.mapSource->update(spawn->x, spawn->z);
  } else if (vehicle && state != "menu" && state != "loading") {
    const std::array<double, 2> f = focus();
    // 3.0.0: boost road-chunk parsing budget while watching so observed buses spawn quickly instead of staying phantoms
    const double mapBudget = state == "drive" ? (watcher ? 18.0 : 5.0) : 25.0;
    app.map->update(f[0], f[1], mapBudget);
    if (app.mapSource && app.mapSource->isSeamless()) app.mapSource->update(f[0], f[1]);
  }
  const bool placingRoadBusy = state == "placing" && app.map && app.map->pieces && app.map->hasPendingWork();
  if (signalsDirty && !placingRoadBusy && time - signalsBuilt > 0.6) {
    signalsDirty = false;
    signalsBuilt = time;
    signalHeads->rebuild(*app.world, signals.get());
    collider->remove("signals");
    collider->add({.key = "signals", .rings = nullptr, .ringCounts = nullptr, .ringSkip = nullptr, .segments = nullptr, .discs = signalHeads->poles});
    if (destructibles) destructibles->syncSignals(signalHeads->spots);
    buildPedLights();
    // [issue 3 lane] the stops of the buses along each lane are found anew for the lanes as they are now (game.ts:6480)
    laneStops.clear();
  }
  if (state == "placing") {
    tiles.setInteractiveBudget(looping);
    tiles.setLoadingBurst(looping);
    tiles.update(spawn->x, spawn->z);
    tryPlace();
  } else if (state == "drive") {
    // fingers or keys: follows what the driver last used, unless the settings say otherwise
    const std::string& want = settings.touchControls;
    inputMode = want == "on" ? "touch" : want == "off" ? "keys" : input->mode;
    hud->setInputMode(inputMode);
    setKeyStyle(inputMode == "touch" ? KeyStyle::Touch : KeyStyle::Keys);
    // The arcade mode lets the time run faster – while the autopilot drives, and since 1.7.0 with the
    // player at the wheel too: the world is stepped several times a picture, as often as the picture
    // can wait for (the world's clock goes on by what was really stepped); none of the steps is longer
    // than a tenth of a second, and the vehicle's physics divides each into its own small steps.
    const double rate = gameClock.rate() > 1 ? gameClock.rate() : 1;
    if (gameClock.rate() > 1 && rate == 1) {
      gameClock.setRate(1);
      if (gameClock.real()) clockJumped();
    }
    const double tSim = plat::nowMs();
    if (plateEditorOpen()) {
      // License plate editor modal is open: freeze driving physics/world clock while typing.
      acc = 0;
    } else if (rate > 1) {
      // (in as few steps as the world's parts allow – none of them is stepped by more than a tenth of a second)
      const int n = std::max(1, static_cast<int>(std::ceil((dt * rate) / 0.1)));
      const double sub = (dt * rate) / n;
      const double t0 = plat::nowMs();
      // (the frame's own share of the time was already counted at its start)
      time -= dt;
      double done = 0;
      for (int i = 0; i < n && state == "drive"; i++) {
        time += sub;
        gameClock.tick(sub);
        stepDrive(sub);
        done += sub;
        if (plat::nowMs() - t0 > 28) break;
      }
      (void)done;
    } else {
      stepDrive(dt);
      gameClock.tick(dt);
      stepLiveGeo(dt);
      hud->liveOffer = walker != nullptr && plat::geolocation() != nullptr;
      hud->liveOn = liveGeoOn;
    }
    frameTimes.sim += plat::nowMs() - tSim;
    if (!autoNotice.empty() && time - startTime > 0.3) {
      const std::string kind = autoNotice;
      autoNotice = "";
      // (they stay: the automated check may take minutes for a frame)
      const auto show = [this](const std::string& id, const std::string& severity, const std::vector<std::pair<std::string, double>>& data = {}) {
        Violation v;
        v.id = id;
        v.severity = severity;
        v.time = time;
        v.x = 0;
        v.z = 0;
        FaultEntry e;
        e.t = plat::dateMs();
        e.id = id;
        e.severity = severity;
        for (const auto& [k, n] : data) {
          v.data.emplace_back(k, n);
          e.data.emplace_back(k, n);
        }
        e.street = rules->context.roadName;
        e.mode = lesson ? lesson->id : "free";
        e.x = 0;
        e.z = 0;
        hud->toast(v, 3600);
        faultLog->add(e);
      };
      if (kind != "yellow") show("redLight", "fail");
      if (kind != "red") show("speed", "minor", {{"limit", 30}, {"speed", 42}});
    }
    // (later: ?tram=1 puts a tram on the nearest track – game.ts:6534)
    if (!autoDemo.empty() && time - startTime > 0.3) {
      std::vector<SpawnJson> stops;
      for (const std::vector<double>& at : autoDemo) {
        const std::optional<SpawnJson> spot = roadSpot(at.size() > 0 ? at[0] : JS_NAN, at.size() > 1 ? at[1] : JS_NAN, "", 200);
        if (spot) stops.push_back(*spot);
      }
      autoDemo.clear();
      startTrip(stops, autoSelf, nullptr);
    }
    // (2.0: never, when the roads of the whole map could not be read)
    if (netGaveUp) presetPending.clear(), autoTour = 0;
    if (!presetPending.empty() && time - startTime > 0.3 && currentLane() && routeGraphNow()) {
      const std::string id = presetPending;
      presetPending = "";
      startPreset(id);
    }
    if (autoTour > 0 && time - startTime > 0.3 && currentLane() && routeGraphNow()) {
      const double km = autoTour;
      autoTour = 0;
      [](Game* self, double km) -> Task<void> {
        const std::optional<TourPreview> tour = co_await self->planTour(km * 1000, std::nullopt);
        if (tour) self->startTrip({}, self->autoSelf, &*tour);
      }(this, km).detach();
    }
    if (!autoMap.empty() && time - startTime > 0.3) {
      const std::string mode = autoMap;
      autoMap = "";
      if (mode == "aerial") settings.reality.aerial = true;
      openMap(mode == "aerial");
    }
    // 2.4 (lane r)
    if (!autoReality.empty() && time - startTime > 0.3) {
      const std::string mode = autoReality;
      autoReality = "";
      openReality();
      if (mode == "test" && reality) {
        const auto [lat, lon] = worldToLatLon(mpos[0], mpos[2]);
        // drawn as if taken looking north-east, a few metres from the car
        if (std::optional<plat::ChosenFile> f = makeTestPanorama(lat + 0.00004, lon, 45)) reality->importFiles({std::move(*f)}).detach();
      }
    }
  }

  double tPart = plat::nowMs();
  const auto lap = [&tPart](double& into) {
    const double now = plat::nowMs();
    into += now - tPart;
    tPart = now;
  };
  VehicleModel& model = this->model();
  // (the aeroplane's model is kept beside the road vehicles': planeAdapter)
  Group& root = def->model == "plane" && planeModel ? *planeModel->root : *model.root;
  // (in the menu the vehicle shown stands still: it is not driven)
  const bool haveCar = vehicle && root.visible && state != "menu" && state != "loading";
  ReplayView* rp = state == "replay" ? replay.get() : nullptr;
  if (haveCar && rp) placeReplay(dt);
  else if (haveCar) {
    Vehicle& v = *vehicle;
    v.getModelPosition(mpos.data());
    root.position.set(mpos[0], mpos[1], mpos[2]);
    root.quaternion.set(v.quat[0], v.quat[1], v.quat[2], v.quat[3]);
    root.updateMatrixWorld(true);
    if (const Trailer* t = trailer.get()) {
      if (truck && def->kind == "truck") truck->setTrailer(t->x, t->y, t->z, t->yaw, t->pitch, t->wheelSpin, t->coupled);
      if (carTrailer && def->model != "truck") carTrailer->place(t->x, t->y, t->z, t->yaw, t->pitch, t->wheelSpin, lastVisual);
    }
    // a motorcycle or bicycle leans into the bend: as far as it must for the speed and the curve
    if (PlayerBike* bike = dynamic_cast<PlayerBike*>(&model)) bike->setLean(bikeLean(v.speed, v.angVel[1]));
    else if (PlayerBicycle* pb = dynamic_cast<PlayerBicycle*>(&model)) pb->setLean(bikeLean(v.speed, v.angVel[1]));
    // the aeroplane: where the flight has it, turned every way it is
    if (aircraft && planeModel) {
      Aircraft& ac = *aircraft;
      root.position.set(ac.pos.x, ac.pos.y, ac.pos.z);
      root.quaternion.set(ac.q[0], ac.q[1], ac.q[2], ac.q[3]);
      root.updateMatrixWorld(true);
      planeModel->update(planeVisual(ac), dt, time);
    }
    const std::array<double, 2> f = focus();
    tiles.update(f[0], f[1]);
    const Vector3 camFwd = Vector3(0, 0, -1).applyQuaternion(app.camera->quaternion);
    props->update(f[0], f[1], camFwd.x, camFwd.z);
    {
      const double hemiScale = std::clamp(app.sky.hemi->intensity / 1.1, 0.12, 1.4);
      grass->setLight(std::get<Vector3>(app.sky.uSunDir->value), app.sky.sun->color, app.sky.sun->intensity / 3.0,
                      app.sky.hemi->color.clone().multiplyScalar(hemiScale),
                      app.sky.hemi->groundColor.clone().multiplyScalar(hemiScale));
    }
    grass->update(f[0], f[1], dt);
    railTrace("frame: the editor's");
    editorFrame();
    railTrace("frame: visuals");
    updateVisuals(dt);
    railTrace("frame: visuals done");
    // a crane posed as it works, the loads of its site where they are
    if (crane)
      if (CraneModel* cm = dynamic_cast<CraneModel*>(&model)) crane->render(*cm, time, state == "drive" && !walker);
    // (off the forklift: nobody on its seat, its display and buttons away)
    if (forklift)
      if (ForkliftModel* fm = dynamic_cast<ForkliftModel*>(&model)) forklift->render(*fm, time, cameraMode == "cockpit" || walker != nullptr, state == "drive" && !walker);
    // the drive written down for its replay
    if (state == "drive") {
      if (const auto due = recorder.due(time)) recorder.push(captureFrame(due->others, due->signals));
    }
  }
  else if (state == "menu" && menuShow()) {
    signals->setWorldClock(gameNow(), plat::timezoneOffsetMin(gameNow()));
    signals->update(dt);
  } else if (state == "menu" || state == "loading") {
    // slow fly-over behind the menu
    const double a = time * 0.05;
    const double cx = menuFocus.x + std::cos(a) * 260;
    const double cz = menuFocus.z + std::sin(a) * 260;
    if (app.mapSource && app.mapSource->isSeamless()) app.mapSource->update(menuFocus.x, menuFocus.z);
    tiles.update(menuFocus.x, menuFocus.z);
    props->update(cx, cz);
    {
      const double hemiScale = std::clamp(app.sky.hemi->intensity / 1.1, 0.12, 1.4);
      grass->setLight(std::get<Vector3>(app.sky.uSunDir->value), app.sky.sun->color, app.sky.sun->intensity / 3.0,
                      app.sky.hemi->color.clone().multiplyScalar(hemiScale),
                      app.sky.hemi->groundColor.clone().multiplyScalar(hemiScale));
    }
    grass->update(cx, cz, dt);
    const double gy = tiles.heightAt(menuFocus.x, menuFocus.z);
    const double base = std::isnan(gy) ? 230 : gy;
    app.camera->position.set(cx, base + 95, cz);
    app.camera->lookAt(menuFocus.x, base + 10, menuFocus.z);
    app.camera->fov = 55;
    app.camera->near = 0.5;
    app.camera->updateProjectionMatrix();
    signals->setWorldClock(gameNow(), plat::timezoneOffsetMin(gameNow()));
    signals->update(dt);
  } else if (state == "theory" && theory) {
    // a theory lesson on the practice yard: its own scene and camera (game/theorymode.ts)
    theory->frame(dt, time);
    if (!ready && theory->ready()) ready = true;
  }
  lap(frameTimes.visuals);
  signs->flush();
  // the test place: built once the ground of the yard is there
  if (showOn && !showBuilt && state == "drive" && tiles.settled()) buildShowroom();
  showGroup->visible = showRail->group->visible = showPeople->group->visible = showOn;
  if (rp) {
    // the replay: the lights, the traffic and the trains as they were then
    const std::shared_ptr<const SignalSnapshot> snap = rp->signals();
    if (snap && snap != replayShown) {
      signals->restore(*snap);
      replayShown = snap;
    }
    rp->traffic();
    rp->trains();
    // (the buses with the line they ran, for their displays)
    const BusLines* bl = traffic->busLines();
    for (ReplayCar* c : rp->carList) {
      const BusLine* l = c->line >= 0 && bl && static_cast<size_t>(c->line) < bl->lines.size() ? bl->lines[static_cast<size_t>(c->line)] : nullptr;
      if (l) {
        c->bus = TrafficCar::Bus{};
        c->bus->line = BusOnLine{.ref = l->ref, .to = l->to};
      } else c->bus.reset();
    }
  }
  if (state != "placing") {
    signalHeads->update(*signals, app.camera->position.x, app.camera->position.z);
    pedHeads->update(*signals, app.camera->position.x, app.camera->position.z);
    if (rp) {
      const std::vector<TrafficCar*> cars(rp->carList.begin(), rp->carList.end());
      static const std::vector<TrafficCar*> noCars;
      static const std::vector<Pedestrian*> noPeds;
      static const std::vector<Cyclist*> noCyclists;
      const bool showVeh = !devTools || devTools->toggles().renderTrafficVehicles;
      const bool showPeds = !devTools || devTools->toggles().renderPedestrians;
      actors->update(showVeh ? cars : noCars, showPeds ? rp->pedList : noPeds, time, showVeh ? rp->cyclistList : noCyclists);
      lap(frameTimes.scene);
      const std::vector<const RailVehicle*> trains(rp->railList.begin(), rp->railList.end());
      railActors->player = nullptr;
      railActors->update(trains, rail->lines);
    } else {
      static const std::vector<TrafficCar*> noCars;
      static const std::vector<Pedestrian*> noPeds;
      static const std::vector<Cyclist*> noCyclists;
      const bool showVeh = !devTools || devTools->toggles().renderTrafficVehicles;
      const bool showPeds = !devTools || devTools->toggles().renderPedestrians;
      actors->update(showVeh ? traffic->cars : noCars, showPeds ? traffic->peds() : noPeds, time,
                     showVeh && traffic->cyclists ? traffic->cyclists->list : noCyclists);
      lap(frameTimes.scene);
      static const std::vector<WildAnimal> noAnimals;
      if (wildView) wildView->update(traffic->wild ? traffic->wild->animals : noAnimals);
      railTrace("frame: trams drawn");  // (2.4, lane t)
      railActors->player = tram ? &tram->v : nullptr;
      railActors->update(rail->vehicles, rail->lines);
    }
    // [stops lane] the stops, the people at the stops – around the camera (game.ts:6686)
    if (transit) transit->setRail(rail.get());
    // the lines: the trams run them (later: roadworks, crossingView, explosion – game.ts:6685)
    railTrace("frame: lines");
    updateLines();
    railTrace("frame: lines done");
  }
  {
    const Vector3& cam = app.camera->position;
    if (state != "placing") {
      // (the player's bus says on its display which line it runs – none: the maker's lettering)
      if (auto* pb = dynamic_cast<PlayerBus*>(&model)) pb->setLine(busLineRef, busLineTo);
      // [stops lane] (the player's bus on its line, its doors open at a stop: the people there get on it like on any other – game.ts:6697)
      if (transit) {
        if (auto* pb = dynamic_cast<PlayerBus*>(&model)) pb->setDoors(busService && busService->doorsOpen ? 1.0 : 0.0);
        std::vector<const TrafficCar*> buses(traffic->cars.begin(), traffic->cars.end());
        TrafficCar own;
        if (busService && busService->doorsOpen && vehicle && !rp) {
          const Vehicle& v = *vehicle;
          const double mid = (def->outline.rear - def->outline.front) / 2;
          own.id = -7;
          own.x = mpos[0] + std::sin(v.yaw) * mid;
          own.z = mpos[2] + std::cos(v.yaw) * mid;
          own.yaw = v.yaw;
          own.length = v.spec.length.value_or(12);
          own.width = v.spec.width.value_or(2.55);
          own.bus = TrafficCar::Bus{};
          own.bus->doors = true;
          buses.push_back(&own);
        }
        railTrace("frame: stops");
        transit->update(cam.x, cam.z, time, dt, *signals, buses);
        railTrace("# frame: stops done");
      }
      // the roadworks and the demonstrations of the day around the camera
      if (roadworks) {
        roadworks->crowdCap = settings.quality == "primitive" ? 10 : settings.quality == "verylow" ? 30 : settings.quality == "low" ? 70 : settings.quality == "medium" ? 140 : 220;
        roadworks->update(roadEvents.get(), signs.get(), cam.x, cam.z, time, dt);
      }
      // the level crossings around the camera: their lights, barriers and bells
      if (crossingView && levelCrossings) {
        if (signs && app.tiles && levelCrossings->revision != levelCrossingSignRev) {
          levelCrossingSignRev = levelCrossings->revision;
          for (auto& [key, tilePtr] : app.tiles->tiles) {
            (void)key;
            if (!tilePtr || tilePtr->header.signs.empty()) continue;
            const TileHeader& th = tilePtr->header;
            const double reach = th.size * 0.5 + 32.0;
            bool nearActive = false;
            for (const auto& cp : levelCrossings->list) {
              if (!cp || passive(*cp)) continue;
              if (std::abs(cp->x - th.cx) <= reach && std::abs(cp->z - th.cz) <= reach) {
                nearActive = true;
                break;
              }
            }
            if (nearActive) signs->rebuildTile(*tilePtr);
          }
        }
        crossingView->update(*levelCrossings, signs.get(), cam.x, cam.z, time);
      }
      // 3.0.0: international border checkpoints (KPP / Customs) within 650 m streaming radius
      if (borderKppView && borderKpp) {
        borderKppView->update(*borderKpp, cam.x, cam.z, time, [this](double gx, double gz) { return groundHeight(gx, gz); });
      }
    }
    // 3.0.0: streamed 3D landmarks & German street details (active on High / Ultra / No Mercy).
    // While placing a drive and waiting for road chunks, defer heavy multi-MB GLB streaming until
    // the 4 nearby road chunks (~1 MB total) finish so GLBs never starve network or worker threads.
    const bool placingWaitingRoads = state == "placing" && looping && app.map && app.map->pieces && spawn &&
                                     !app.map->ready(spawn->x, spawn->z, 1500);
    if (landmarks && app.tiles && state != "loading" && state != "theory" && !placingWaitingRoads) {
      const PolyHavenTier tier = effectivePolyHavenTier(settings);
      const bool active = tier >= PolyHavenTier::Simplified;
      // Raised active/tree streaming budget (650 slots / 1.5 GiB) prevents eviction thrash and
      // keeps custom landmark buildings from being displaced by shared-GLB trees in WASM.
      landmarks->setMaxActive(LandmarkRenderer::DEFAULT_MAX_ACTIVE);
      // Interactive live rendering (looping=true) enforces the strict 4.5/6.0 ms parse/upload
      // budget; offline QA/film tools run with looping=false to preserve synchronous settle.
      landmarks->setInteractive(looping);
      // Interactive driving: cap GPU texture uploads per frame so multi-texture GLBs stream in smoothly.
      app.renderer.maxTextureUploadsPerFrame = looping ? 3 : 0;
      app.renderer.maxTextureUploadBytesPerFrame = looping ? (16ull * 1024ull * 1024ull) : 0ull;
      if (app.tiles) {
        app.tiles->setInteractiveBudget(looping);
        app.tiles->setLoadingBurst(looping && state == "placing");
      }
      const double radiusScale = (tier == PolyHavenTier::Simplified) ? 1.15 : 1.50;
      double lx = cam.x, lz = cam.z;
      double vx = 0.0, vz = 0.0;
      if (haveCar && !rp && cameraMode != "dev") {
        const std::array<double, 2> lf = focus();
        lx = lf[0];
        lz = lf[1];
        if (vehicle && !(walker && walkerAway())) {
          vx = vehicle->vel[0];
          vz = vehicle->vel[2];
        }
      }
      landmarks->setNight(landmarkNightFactor(beams ? beams->sunElevation : 52.0),
                          std::get<Vector3>(app.sky.uSunDir->value),
                          std::get<Color>(app.sky.uZenith->value),
                          std::get<Color>(app.sky.uHorizon->value));
      landmarks->update(lx, lz, *app.tiles, active, radiusScale, vx, vz, looping);
      syncLandmarkColliders();
    }
  }
  // (later: explosion – game.ts:6708)
  headlights(dt, haveCar && !rp ? &model : nullptr);
  // --- 2.6 lane c: a scene's clock and actions, a ride along a line, a camera path's preview ---
  laneCStep(dt);
  // --- end 2.6 lane c ---
  // the server: the progress kept in step, the own vehicle sent, the other players drawn (net/online.h; lane m)
  if (online) {
    net::Snapshot self;
    online->frame(dt, haveCar && !rp && netSelf(self) ? &self : nullptr);
    // 3.0.0: remote players honking nearby (rising edge, within 120 m) -> procedural horn through WebAudio
    const std::vector<net::RemoteHorn> horns = online->takeRemoteHorns();
    if (!horns.empty() && audio) {
      const AudioContext hctx = audio->context();
      const GainNode hmaster = audio->masterGain();
      if (hctx && hmaster && hctx.state() == "running") {
        const double lx = app.camera->position.x;
        const double lz = app.camera->position.z;
        for (const net::RemoteHorn& h : horns) {
          const double hd = std::hypot(h.x - lx, h.z - lz);
          if (hd <= 120.0) net::playRemoteHorn(hctx, hmaster, h.x - lx, h.z - lz, hd);
        }
      }
    }
  }

  // 3.0.0 Pro: DevTools renderer sync, fog & subsystem visibility kill-switches + 3D DebugDraw
  static const DevToolsToggles kDefaultDevToggles;
  const DevToolsToggles& devTog = devTools ? devTools->toggles() : kDefaultDevToggles;
  if (devTools) devTools->syncRenderer(app.renderer);
  // Fog kill-switch: temporarily remove scene->fog while disabled, restore exact shared_ptr when enabled.
  {
    const bool hideFog = devTog.renderDebugFlags().disableFog;
    if (hideFog) {
      if (!devFogHidden_) {
        savedFog_ = app.scene->fog;
        app.scene->fog.reset();
        devFogHidden_ = true;
      }
    } else if (devFogHidden_) {
      app.scene->fog = savedFog_;
      savedFog_.reset();
      devFogHidden_ = false;
    }
  }
  // Restore any scenery child nodes hidden on the previous frame (re-applied below if still disabled).
  if (!devSavedVis_.empty()) {
    for (auto& kv : devSavedVis_) {
      if (const ObjectPtr obj = kv.first.lock()) obj->visible = kv.second;
    }
    devSavedVis_.clear();
  }
  std::string devMirrorMode = settings.mirrors;
  if (devTools) {
    if (!devTog.renderMirrors) devMirrorMode = "off";
    const bool showVeh = devTog.renderTrafficVehicles;
    const bool showPeds = devTog.renderPedestrians;
    if (app.tiles && app.tiles->group) app.tiles->group->visible = devTog.renderTerrain;
    if (landmarks) landmarks->setLayerVisible(devTog.renderLandmarks);
    if (grass) grass->setEnabled(devTog.renderGrass && settings.graphics.weatherFx);
    if (actors) {
      actors->group->visible = showVeh || showPeds;
      if (actors->people) actors->people->group->visible = showPeds;
    }
    if (transit) transit->people.group->visible = showPeds;
    if (railActors && railActors->group) railActors->group->visible = devTog.renderRail;
    if (showRail && showRail->group) showRail->group->visible = showOn && devTog.renderRail;
    if (app.sky.dome) app.sky.dome->visible = devTog.renderSkyWeather;
    if (outdoors) outdoors->view.group->visible = devTog.renderSkyWeather;
    if (far) far->group->visible = devTog.renderFarTerrain && settings.graphics.farView > 0;
    if (props) {
      // Apply the trees kill-switch only when its toggle changes so external visibility
      // state (e.g. selectively hiding treeModels for capture/tests) is not clobbered every frame.
      if (!devRenderTreesInit_ || devRenderTreesLast_ != devTog.renderTrees) {
        props->treeModels.group->visible = devTog.renderTrees;
        devRenderTreesInit_ = true;
        devRenderTreesLast_ = devTog.renderTrees;
      }
      props->parked.expGroup->visible = devTog.renderProps;
      props->lookGroup->visible = devTog.renderProps;
    }
    if (wading) wading->group->visible = devTog.renderFx;
    if (damageRig) damageRig->worldGroup->visible = devTog.renderFx;
    if (!devTog.renderFx) {
      if (skidMarks && skidMarks->mesh) skidMarks->mesh->visible = false;
      if (c26 && c26->wheelFx && c26->wheelFx->points) c26->wheelFx->points->visible = false;
      if (beams) {
        if (beams->glow.points) beams->glow.points->visible = false;
        if (beams->glow.beams) beams->glow.beams->visible = false;
      }
    }
    if (!devTog.renderProps || !devTog.renderTrees) {
      // Hide per-tile props / trees / signs / parked cars inside TileManager's group, restoring on enable.
      const auto hideSaved = [this](const ObjectPtr& sp) {
        if (!sp) return;
        devSavedVis_.emplace_back(sp, sp->visible);
        sp->visible = false;
      };
      std::function<void(Object3D&, int)> walk = [&](Object3D& o, int depth) {
        if (depth > 3) return;
        const std::string& n = o.name;
        if (!devTog.renderProps) {
          const bool propNode = (n == "lamps" || n == "lamp glass" || n == "lamp light" || n == "parkedCars" || n == "objects:model" ||
                                 n.rfind("objects:", 0) == 0);
          if (propNode) {
            if (auto sp = o.shared_from_this()) {
              hideSaved(sp);
              return;
            }
          }
        }
        if (!devTog.renderTrees && (n == "trees0" || n == "trees1" || n == "trees2" || n == "trees3")) {
          if (auto sp = o.shared_from_this()) {
            hideSaved(sp);
            return;
          }
        }
        for (const ObjectPtr& c : o.children) {
          if (!c) continue;
          if (!devTog.renderProps && c->type == ObjectType::Group) {
            bool signGroup = false;
            for (const ObjectPtr& gch : c->children) {
              if (gch && gch->name == "signs") {
                signGroup = true;
                break;
              }
            }
            if (signGroup) {
              hideSaved(c);
              continue;
            }
          }
          walk(*c, depth + 1);
        }
      };
      if (app.tiles && app.tiles->group) {
        for (const ObjectPtr& tc : app.tiles->group->children) {
          if (tc) walk(*tc, 0);
        }
      }
    }
  }

  // 3.0.0 Pro: 3D DebugDraw snapshot (only built when any debug layer is enabled).
  if (devTools && debugDraw) {
    const DebugDrawFlags dflags = devTog.debugDrawFlags();
    if (dflags.anyLayerEnabled()) {
      DebugDrawData dd;
      if (haveCar && !rp && vehicle) {
        Vehicle& v = *vehicle;
        v.getModelPosition(mpos.data());
        dd.hasVehicle = true;
        dd.vehicleX = mpos[0];
        dd.vehicleY = mpos[1];
        dd.vehicleZ = mpos[2];
        const Quaternion qv(v.quat[0], v.quat[1], v.quat[2], v.quat[3]);
        Euler eu;
        eu.setFromQuaternion(qv, Euler::YXZ);
        dd.vehicleYaw = eu.y;
        dd.vehiclePitch = eu.x;
        dd.vehicleRoll = eu.z;
        dd.vehicleLength = v.spec.length.value_or(4.65);
        dd.vehicleWidth = v.spec.width.value_or(1.76);
        dd.vehicleHeight = def && def->model == "car" ? 1.46 : 2.6;
        dd.hasWheels = true;
        for (int i = 0; i < 4; i++) {
          const WheelState& wh = v.wheels[static_cast<size_t>(i)];
          dd.wheels[static_cast<size_t>(i)] = DebugWheel{wh.hx, wh.hy, wh.hz, v.spec.wheelRadius, wh.contact};
        }
        if (damageRig && damageAttachedTo == &model) {
          const JBeamChassis& jb = damageRig->jbeam();
          const auto& nodes = jb.nodes();
          dd.jbeamNodes.reserve(JB_NODE_COUNT);
          for (int i = 0; i < JB_NODE_COUNT && i < static_cast<int>(nodes.size()); i++) {
            const Vector3& p = nodes[static_cast<size_t>(i)].pos;
            dd.jbeamNodes.push_back(DebugJBeamNode{p.x, p.y, p.z});
          }
          const auto& beamsList = jb.beams();
          dd.jbeamBeams.reserve(beamsList.size());
          for (const JBeamBeam& bm : beamsList) {
            if (bm.a < 0 || bm.b < 0 || bm.a >= JB_NODE_COUNT || bm.b >= JB_NODE_COUNT) continue;
            dd.jbeamBeams.push_back(DebugJBeamBeam{static_cast<uint16_t>(bm.a), static_cast<uint16_t>(bm.b),
                                                   static_cast<uint8_t>(bm.broken ? 2 : (bm.buckled ? 1 : 0))});
          }
        }
        dd.hasSun = true;
        dd.sunOrigin = Vector3(mpos[0], mpos[1] + 4.0, mpos[2]);
        if (app.sky.uSunDir) dd.sunDir = std::get<Vector3>(app.sky.uSunDir->value);
        if (collider) {
          std::vector<std::array<double, 10>> prims;
          collider->collectNear(mpos[0], mpos[2], 70.0, prims);
          dd.colliders.reserve(prims.size());
          for (const auto& row : prims) {
            dd.colliders.push_back(DebugColliderPrim{static_cast<uint8_t>(row[0]), row[1], row[2], row[3], row[4], row[5], row[6], row[7]});
          }
        }
        if (traffic) {
          dd.traffic.reserve(traffic->cars.size());
          for (const TrafficCar* c : traffic->cars) {
            if (!c) continue;
            const double dx = c->x - mpos[0], dz = c->z - mpos[2];
            if (dx * dx + dz * dz > 160.0 * 160.0) continue;
            const double fx = -std::sin(c->yaw), fz = -std::cos(c->yaw);
            dd.traffic.push_back(DebugVehicleBox{c->x, c->y, c->z, c->yaw, c->length > 0.2 ? c->length : 4.4,
                                                 c->width > 0.2 ? c->width : 1.8, 1.45, fx * c->v, 0.0, fz * c->v});
          }
          const auto& peds = traffic->peds();
          dd.pedestrians.reserve(peds.size());
          for (const Pedestrian* p : peds) {
            if (!p) continue;
            const double dx = p->x - mpos[0], dz = p->z - mpos[2];
            if (dx * dx + dz * dz > 120.0 * 120.0) continue;
            dd.pedestrians.push_back({p->x, p->y, p->z, p->yaw, 0.32, 1.75});
          }
        }
        if (devTog.dbgRoadLines && rules && rules->context.onRoad) {
          if (Lane* lane = currentLane(); lane && lane->edge) {
            DebugPolyline pl;
            pl.closed = false;
            const double sA = std::min(lane->s0, lane->s1);
            const double sB = std::max(lane->s0, lane->s1);
            const double step = 8.0;
            for (double s = sA; s <= sB + 1e-3; s += step) {
              const double ss = std::min(s, sB);
              PolySample smp;
              samplePolyline(lane->edge->pl, ss, smp);
              const double x = smp.x + smp.tz * lane->off;
              const double z = smp.z - smp.tx * lane->off;
              const double gy = app.tiles ? app.tiles->heightAt(x, z) : mpos[1];
              pl.points.emplace_back(x, std::isfinite(gy) ? gy : mpos[1], z);
              if (ss >= sB - 1e-6) break;
            }
            if (pl.points.size() >= 2) dd.roadLines.push_back(std::move(pl));
          }
        }
      }
      debugDraw->update(dd, dflags);
    } else {
      debugDraw->update(DebugDrawData{}, dflags);
    }
  }

  // 3.0.0 Pro: only collect per-draw-name buckets while DevTools is open (zero overhead otherwise)
  if (devTools && devTools->isOpen()) app.renderer.info.byName = &devByName;

  // 2.4 (lane r): the panel covers the window – only a 360° panorama is drawn, not the world behind it
  bool sideMirrorDrawn = false;
  if (state == "reality") {
    if (reality) reality->render(app.renderer, app.canvas);
  } else if (state == "map") {
    // the map covers the window: nothing of the world needs drawing
    // 2.4 (lane p): … but a panorama of the photo viewer, opened from the map's photos, is drawn
    if (online) online->renderViewer(app.renderer, app.canvas);
  }
  else if (haveCar && rp) {
    replayCamera();
    app.renderer.setWorldOrigin(app.camera->position.x, app.camera->position.z);
    updateOutdoors(dt, model);
    far->setSky(app.sky.uSunDir, app.sky.uZenith, app.sky.uHorizon, app.sky.uSunColor);
    far->update(app.camera->position.x, app.camera->position.z);
    scenePlate(*this);  // (2.6 lane c)
    app.render(replayRoot().position);
  } else if (haveCar) {
    updateCamera(dt);
    // Keep the 500 m-snapped floating origin synced smoothly every frame across main and mirror passes.
    app.renderer.setWorldOrigin(app.camera->position.x, app.camera->position.z);
    updateOutdoors(dt, model);
    // the player's own figure: on foot, when the camera is not their eyes (not on the way in or out, not riding transit)
    footFigure();
    far->setSky(app.sky.uSunDir, app.sky.uZenith, app.sky.uHorizon, app.sky.uSunColor);
    far->update(app.camera->position.x, app.camera->position.z);
    const std::string& mode = devMirrorMode;
    const bool highOrLower = (settings.quality == "high" || effectivePolyHavenTier(settings) <= PolyHavenTier::Simplified);
    const double farMirror = std::min(highOrLower ? 220.0 : 450.0, app.tiles->viewRadius * 0.4);
    const Vector3& mainFocus = watcher ? tmpV.set(watcher->at.x, watcher->at.y, watcher->at.z)
                              : (cameraMode == "dev" && free.hasFocus ? free.focus : model.root->position);
    const bool inSeatNow = state == "drive" && !rp && !walker && !watcher && doorT < 0;
    const bool hudMirrorActive = inSeatNow && cameraMode == "cockpit" && mode != "off" && settings.insideMirror.mode == "hud";
    const bool staggerMirrors = (mode != "full") || highOrLower;
    // 3.0.0: stagger HudMirror and side mirrors across separate frames (at most 1 mirror pass per frame on high / alternate)
    const bool deferToHudMirror = staggerMirrors && hudMirrorActive && frames >= 4 && ((frames & 1) == 0);
    bool sceneMatricesUpdated = false;
    if (cameraMode == "cockpit" && mode != "off" && !walker && !deferToHudMirror) {
      const std::vector<std::unique_ptr<Mirror>>& mirrors = model.mirrors;
      std::vector<std::pair<Mirror*, Vector3>> activeMirrors;
      activeMirrors.reserve(mirrors.size() + 1);
      for (const std::unique_ptr<Mirror>& m : mirrors) {
        if (m && m->enabled && (m->externalGlass || (m->mesh && m->mesh->visible))) {
          activeMirrors.emplace_back(m.get(), eyeWorld);
        }
      }
      Mirror* instMirror = model.dualControlsVisible() ? model.instructorMirror() : nullptr;
      if (instMirror && instMirror->enabled) {
        const Vector3 instEyeWorld = model.instructorEyeLocal().applyMatrix4(model.root->matrixWorld);
        activeMirrors.emplace_back(instMirror, instEyeWorld);
      }
      if (!activeMirrors.empty()) {
        // Update scene world matrices once per frame (reused by all mirror passes and the main render pass)
        app.sky.follow(*app.camera, mainFocus);
        app.scene->updateMatrixWorld();
        sceneMatricesUpdated = true;
        app.renderer.skipMatrixUpdate = true;
        // (each mirror in the frame of what it is fixed to: the motorcycle's turn with the handlebar and lean with it)
        const auto render = [&](Mirror& m, const Vector3& mEyeWorld) {
          Object3D* parent = m.mesh ? m.mesh->parent : nullptr;
          m.render(app.renderer, *app.scene, (parent ? parent : model.root.get())->matrixWorld, mEyeWorld, farMirror);
        };
        // --- 2.6 lane perf (part C, docs/PERF-RESEARCH.md §C): the mirrors with less detail – a mirror's picture is small
        //     on the screen: no grass, no facade details, the tile layers' thin triangles left out sooner, and what is
        //     smaller than a quarter of a degree left out (the sun's shadow map is the screen's: renderer.h) ---
        const bool lessDetail = mirrorDetailCut;
        const bool grassWas = grass && grass->enabled();
        std::vector<Object3D*> hiddenFullTrees;
        if (lessDetail) {
          app.tiles->detailFor(eyeWorld.x, eyeWorld.z, true);
          app.tiles->showFacadeDetail(false);
          if (grassWas) grass->setEnabled(false);
          // 3.0.0: skip 10k-tri full-LOD tree crowns inside small 256px mirrors (mid/impostor trees remain visible)
          if (props && props->treeModels.group) {
            for (const ObjectPtr& ch : props->treeModels.group->children) {
              if (ch && ch->visible && ch->name == "trees:model:full") {
                ch->visible = false;
                hiddenFullTrees.push_back(ch.get());
              }
            }
          }
          app.renderer.smallCull = 0.004;
        }
        // --- lane perf: end ---
        if ((!staggerMirrors && mode == "full") || frames < 4) {
          for (const auto& [m, mEye] : activeMirrors) {
            render(*m, mEye);
            sideMirrorDrawn = true;
          }
        } else {
          const auto& [m, mEye] = activeMirrors[static_cast<size_t>(mirrorTurn++) % activeMirrors.size()];
          render(*m, mEye);
          sideMirrorDrawn = true;
        }
        // --- 2.6 lane perf: the screen's detail again (its tile layers: App::render) ---
        if (lessDetail) {
          app.tiles->showFacadeDetail(true);
          if (grassWas) grass->setEnabled(true);
          for (Object3D* ch : hiddenFullTrees) ch->visible = true;
          app.renderer.smallCull = 0;
        }
        // --- lane perf: end ---
      }
    }
    lap(frameTimes.mirrors);
    scenePlate(*this);  // (2.6 lane c: a scene's words over the picture)
    // When a scenario sign plate (c26->scene) is active, allow updating its matrixWorld before the main pass
    if (sceneMatricesUpdated && c26 && c26->scene) {
      app.renderer.skipMatrixUpdate = false;
      sceneMatricesUpdated = false;
    }
    // 3.0.0: gentle angular culling of sub-2px distant micro-props keeps GPU load uniform across dense city zones
    const double prevMainSmallCull = app.renderer.smallCull;
    const bool ultraMain = settings.quality == "ultra" || settings.quality == "nomercy";
    const bool highMain = settings.quality == "high";
    app.renderer.smallCull = ultraMain ? 0.0012 : (highMain ? 0.0038 : 0.0055);
    app.render(mainFocus);
    app.renderer.smallCull = prevMainSmallCull;
    if (sceneMatricesUpdated) app.renderer.skipMatrixUpdate = false;
    lap(frameTimes.render);
    // rain and snow on the windscreen, the wipers ("No mercy" graphics – 1.7.0: "very high" –, from the driver's seat): after the picture, which it keeps for its blur
    {
      const WeatherState& wn = weatherNow();
      struct {
        double x = 0, z = 0;
      } wind;
      windVector(wn, wind);
      WindscreenView& ws = *windscreen;
      const double wsCrackLvl = damageRig ? damageRig->windscreenCrackIntensity() : 0.0;
      const double wsCrackObs = damageRig ? damageRig->windscreenObscuration01() : 0.0;
      ws.frame({.renderer = &app.renderer,
                .scene = app.scene.get(),
                .camera = app.camera.get(),
                .model = &model,
                .detail = settings.graphics.vehicleDetail && (settings.graphics.weatherFx || wsCrackLvl > 0.01) && !aircraft,
                .cockpit = cameraMode == "cockpit" && !walker && doorT < 0 && !watcher,
                .dt = state == "drive" ? dt : 0,
                .rain = rainIntensity(wn),
                .snow = snowIntensity(wn),
                .temperature = wn.temperature,
                .roadWet = wn.wet,
                .windX = wind.x,
                .windZ = wind.z,
                .heater = vehicle->engineRunning,
                .washer = input->washer(),
                .light = app.sky.hemi->intensity / 1.2,
                .crackTex = damageRig ? damageRig->windscreenCrackDataTex() : TexturePtr(),
                .crackIntensity = wsCrackLvl,
                .crackObscuration = wsCrackObs});
      hud->setWipers(walker || aircraft ? std::nullopt : std::optional<std::string>(ws.mode));
      if (ws.blindFor > 4 && state == "drive") rules->note("noView", "minor", {}, 60);
    }
    // 2.7.0 / 3.0.0: live 3D engine & gearbox cutaway PiP window (active when detailed 3D models are enabled)
    if (drivetrainView) {
      const bool dtActive = effectiveExperimentalModels(settings) && state == "drive" && vehicle && !walker && !aircraft && !tram && (!crane || def->model != "towerCrane");
      DrivetrainState dts;
      if (dtActive) {
        const Vehicle& v = *vehicle;
        dts.rpm = v.rpm;
        dts.idleRpm = v.spec.idleRpm;
        dts.limiterRpm = v.spec.limiterRpm;
        dts.throttle = input ? input->c.throttle : 0.0;
        dts.clutch = std::max(input ? input->c.clutch : 0.0, v.clutchPedal);
        dts.automatic = v.spec.transmission == "automatic";
        dts.selector = input ? input->c.gear : 0;
        dts.gear = dts.automatic ? (dts.selector == 1 ? std::max(1, v.gear) : dts.selector) : v.gear;
        dts.engineRunning = v.engineRunning;
        dts.speed = v.speed;
        if (v.gear > 0 && static_cast<size_t>(v.gear - 1) < v.spec.gearRatios.size()) dts.gearRatio = v.spec.gearRatios[static_cast<size_t>(v.gear - 1)];
        else if (v.gear == -1) dts.gearRatio = v.spec.reverseRatio;
        dts.converterLocked = dts.automatic && v.spec.auto_ && v.speed > 9.0 && v.gear >= 3;
      }
      drivetrainView->update(dts, dt, settings.drivetrainView, dtActive);
      if (drivetrainView->visible()) {
        Vector2 vs;
        app.renderer.getSize(vs);
        const int vw = static_cast<int>(vs.x), vh = static_cast<int>(vs.y);
        drivetrainW = std::clamp(static_cast<int>(vw * 0.24), 200, 340);
        drivetrainH = static_cast<int>(drivetrainW * 0.62);
        const int px = std::max(8, vw - drivetrainW - 14);
        const int py = 148;
        drivetrainView->render(app.renderer, vw, vh, px, py, drivetrainW, drivetrainH);
        const auto gStr = [](int g, bool automatic) -> std::string {
          if (automatic && g == -2) return "P";
          if (g == -1) return "R";
          if (g == 0) return "N";
          return automatic ? ("D" + std::to_string(g)) : std::to_string(g);
        };
        const std::string kindTxt = tr(dts.automatic ? "drivetrainAuto" : "drivetrainManual", settings.lang);
        std::string gTxt = gStr(dts.gear, dts.automatic);
        if (drivetrainView->shifting() && drivetrainView->prevGear() != drivetrainView->curGear())
          gTxt = gStr(drivetrainView->prevGear(), dts.automatic) + " → " + gTxt;
        drivetrainBadgeText = kindTxt + " · " + gTxt + " · " + std::to_string(static_cast<int>(std::lround(dts.rpm))) + " RPM";
        if (!dts.automatic && dts.clutch > 0.15) drivetrainBadgeText += " · " + tr("drivetrainClutchOpen", settings.lang);
      } else {
        drivetrainBadgeText.clear();
      }
    }
  } else if (state != "placing" || !looping) {
    // Skip 3D world/shadow/reflection passes while the opaque full-screen loading overlay covers the viewport.
    app.render(state == "theory" && theory ? theory->focus : menuFocus);
  }
  // --- 2.6 lane c: a saved view's picture, a movie's frame – of the picture just drawn ---
  afterPicture(dt);
  // --- end 2.6 lane c ---
  {
    Vector2 viewSize;
    app.renderer.getSize(viewSize);
    const double vw = viewSize.x, vh = viewSize.y;
    const Lang& lang = settings.lang;
    // the timers over the traffic lights near by (ui/signaltimers.ts): while driving, not in lessons and tests
    if (state == "drive" && !lesson && settings.signalTimers) {
      if (!signalTimers) {
        signalTimers = std::make_unique<SignalTimers>(ui);
        // a tap on a label switches its traffic lights on to their next phase at once
        signalTimers->onTap = [this](int controller) { signals->skip(controller); };
      }
      signalTimers->setHint(tr("signalTimers.hint", lang));
      // [2.2.3 issue #6 item 11] the temporary lights of the road works near by: how long they stay as they are
      signalTimers->works.clear();
      if (roadEvents && !walker) {
        const Vector3& cam = app.camera->position;
        for (auto& [zid, zp] : roadEvents->zones) {
          WorkZone& z = *zp;
          if (z.control != "light" || std::abs(z.x - cam.x) > 200 || std::abs(z.z - cam.z) > 200) continue;
          for (const WorksLayout::Light& l : roadEvents->worksLayout(z).lights) {
            const WorksChange c = worksChange(z, l.group, signals->time);
            // (amber and red-amber: how long until the next red or green, as the display under the head counts)
            signalTimers->works.push_back(SignalTimers::WorksTimer{l.x, l.y - 0.4, l.z, l.yaw, SignalChange{c.left, c.next}});
          }
        }
      }
      if (walker) signalTimers->update(*app.camera, vw, vh, settings.uiScale, signalHeads->spots, &pedPoles, *signals);
      else signalTimers->update(*app.camera, vw, vh, settings.uiScale, signalHeads->spots, nullptr, *signals);
    } else if (signalTimers) signalTimers->hide();
    // the labels over the queues near by (ui/queuelabels.ts): while driving, not in lessons and tests
    if (state == "drive" && !lesson && settings.queueLabels && traffic) {
      if (!queueLabels) queueLabels = std::make_unique<QueueLabels>(ui);
      queueLabels->update(*app.camera, vw, vh, settings.uiScale, traffic->cars, signals.get(), lang);
    } else if (queueLabels) queueLabels->hide();
    // how far any mirror's picture reaches, and whether the player is sitting in the driver's seat
    const bool highOrLower = (settings.quality == "high" || effectivePolyHavenTier(settings) <= PolyHavenTier::Simplified);
    const double farMirror = std::min(highOrLower ? 220.0 : 450.0, tiles.viewRadius * 0.4);
    const bool inSeat = state == "drive" && haveCar && !rp && !walker && !watcher && doorT < 0;
    // the inside mirror where the player put it: moved in the car, or its picture in the HUD (ui/hudmirror.ts)
    // 3.0.0: on high / alternate, update HudMirror only when no side mirror rendered this frame (<= 1 mirror/frame)
    const bool hudRefresh = devMirrorMode != "off" && ((devMirrorMode == "full" && !highOrLower) || (!sideMirrorDrawn && (frames & 1) == 0));
    const bool hudMirrorCut = hudRefresh && mirrorDetailCut && inSeat && cameraMode == "cockpit" &&
                              settings.insideMirror.mode == "hud";
    const bool prevGrass = grass && grass->enabled();
    std::vector<Object3D*> hudHiddenTrees;
    if (haveCar) app.renderer.skipMatrixUpdate = true;
    if (hudMirrorCut) {
      app.tiles->detailFor(eyeWorld.x, eyeWorld.z, true);
      app.tiles->showFacadeDetail(false);
      if (prevGrass) grass->setEnabled(false);
      if (props && props->treeModels.group) {
        for (const ObjectPtr& ch : props->treeModels.group->children) {
          if (ch && ch->visible && ch->name == "trees:model:full") {
            ch->visible = false;
            hudHiddenTrees.push_back(ch.get());
          }
        }
      }
      app.renderer.smallCull = 0.004;
    }
    if (!hudMirror) hudMirror = std::make_unique<HudMirror>(ui, MirrorHost{app.renderer, *app.scene, *app.camera, app.canvas}, settings);
    hudMirror->frame({.mirrors = (haveCar && devMirrorMode != "off") ? &model.mirrors : nullptr,
                      .cockpit = inSeat && cameraMode == "cockpit",
                      .eye = eyeWorld,
                      .eyeLocal = haveCar ? std::optional<Vector3>(model.eye) : std::nullopt,
                      .far = farMirror,
                      .refresh = hudRefresh,
                      .lang = lang});
    if (hudMirrorCut) {
      app.tiles->showFacadeDetail(true);
      if (prevGrass) grass->setEnabled(true);
      for (Object3D* ch : hudHiddenTrees) ch->visible = true;
      app.renderer.smallCull = 0;
      app.tiles->detailFor(app.camera->position.x, app.camera->position.z);
    }
    // looking into a mirror: one of the vehicle's mirrors large over the upper half of the picture (ui/mirrorzoom.ts)
    if (input) {
      const bool look = inSeat && (cameraMode == "cockpit" || cameraMode == "chase");
      if (!mirrorZoom) mirrorZoom = std::make_unique<MirrorZoomPanel>(ui, *input, MirrorHost{app.renderer, *app.scene, *app.camera, app.canvas});
      mirrorZoom->frame({.mirrors = (look && devMirrorMode != "off") ? &model.mirrors : nullptr, .cockpit = cameraMode == "cockpit", .eye = eyeWorld, .far = farMirror, .lang = lang});
    }
    if (haveCar) app.renderer.skipMatrixUpdate = false;
  }
  }  // !pause3dMenu
  // 2.4 (lane r)
  if (state == "reality") {
    // (the page is ready once a panorama shows, a picture is chosen, or nothing comes)
    realityFrames++;
    if (!ready && reality) {
      const Json info = reality->debugInfo();
      if ((info.at("panoActive").isBool() && info.at("panoActive").boolean) || (!info.at("current").isNull() && realityFrames > 6) || realityFrames > 60) ready = true;
    }
  } else realityFrames = 0;
  if (state == "map") {
    if (++mapFrames > 3) ready = true;
  } else mapFrames = 0;
  if (!ready && tiles.settled() && frames > 6 && (state == "drive" || state == "menu" || state == "intro")) {
    if (!autoMap.empty() || !autoReality.empty()) {
      /* the reality view or the map is about to open */
    } else if (state != "drive" || time - startTime > jsNumber(URLSearchParams(plat::locationSearch()).get("wait").value_or("0"))) ready = true;
  }
  if (state == "drive") {
    frameTimes.total += plat::nowMs() - tFrame;
    frameTimes.frames++;
  }
  if (perfLog().enabled()) {
    const double cpuFrameMs = std::max(0.0, plat::nowMs() - tFrame);
    const char* sceneTag = "other";
    if (bigMap && bigMap->isOpen()) sceneTag = bigMap->perfSceneTag();
    else if (state == "drive") sceneTag = "drive";
    else if (state == "menu" || state == "intro") sceneTag = "menu";
    else if (state == "pause") sceneTag = "pause";
    static double prevPerfSim = 0.0;
    static double prevPerfRender = 0.0;
    const double dSim = std::max(0.0, frameTimes.sim - prevPerfSim);
    const double dRender = std::max(0.0, frameTimes.render - prevPerfRender);
    prevPerfSim = frameTimes.sim;
    prevPerfRender = frameTimes.render;
    FramePerfSample fsmp;
    fsmp.scene = sceneTag;
    fsmp.dtMs = dt * 1000.0;
    fsmp.cpuFrameMs = cpuFrameMs;
    fsmp.simMs = dSim;
    fsmp.render3dMs = dRender;
    fsmp.pause3d = pause3dMenu;
    perfLog().recordFrame(fsmp);
  }
  // 3.0.0 Pro: DevTools telemetry update (after all render passes & HUD mirrors) + Crash Inspector trigger button
  // 3.0.9 perf: Skip DevTools telemetry sampling when 3D rendering is paused in menus/map and DevTools panel is closed.
  if (devTools && (!pause3dMenu || devTools->isOpen())) {
    DevToolsHost host;
    host.captureFromRenderer(app.renderer);
    const double frameMs = dt * 1000.0;
    host.frameMs = frameMs;
    host.fps = dt > 1e-6 ? 1.0 / dt : 0.0;
    if (!devPrevTimesInit_) {
      devPrevTimes_ = DevPrevTimes{frameTimes.sim, frameTimes.visuals, frameTimes.scene, frameTimes.mirrors, frameTimes.render, frameTimes.total};
      devPrevTimesInit_ = true;
    }
    const auto delta = [](double cur, double& prev) {
      const double d = std::max(0.0, cur - prev);
      prev = cur;
      return d;
    };
    host.simMs = delta(frameTimes.sim, devPrevTimes_.sim);
    host.visualsMs = delta(frameTimes.visuals, devPrevTimes_.visuals);
    host.sceneMs = delta(frameTimes.scene, devPrevTimes_.scene);
    host.mirrorsMs = delta(frameTimes.mirrors, devPrevTimes_.mirrors);
    host.renderMs = delta(frameTimes.render, devPrevTimes_.render);
    host.totalMs = delta(frameTimes.total, devPrevTimes_.total);
    if (host.totalMs <= 0.0) host.totalMs = frameMs;
    host.otherMs = std::max(0.0, host.totalMs - (host.simMs + host.visualsMs + host.sceneMs + host.mirrorsMs + host.renderMs));
    host.tilesLoaded = app.tiles ? static_cast<int>(app.tiles->tiles.size()) : 0;
    host.landmarksLoaded = landmarks ? static_cast<int>(landmarks->stats().loadedBuildings) : 0;
    host.trafficCars = traffic ? static_cast<int>(traffic->cars.size()) : 0;
    host.pedestrians = traffic ? static_cast<int>(traffic->peds().size()) : 0;
    host.railVehicles = rail ? static_cast<int>(rail->vehicles.size()) : 0;
    if (devTools->isOpen() && !devByName.empty()) {
      host.byName.reserve(devByName.size());
      for (const auto& [name, counts] : devByName) host.byName.push_back(DevToolsHost::Bucket{name, counts.first, counts.second});
    }
    devTools->update(host, plat::nowMs() / 1000.0);
  }
  app.renderer.info.byName = nullptr;
  if (crashInspectorBtn) {
    const bool showBtn = crashTest && crashTest->active && crashInspector && crashInspector->frameCount() > 0 && !crashInspector->isInspecting() &&
                         !(crashInspectorPanel && crashInspectorPanel->isOpen());
    if (crashInspectorBtn.hidden() == showBtn) crashInspectorBtn.hidden(!showBtn);
  }
}

void Game::setWaterReflectionOverride(int width, int height, bool forceEveryFrame, double fixedWaterY) {
  reflOverrideW_ = std::max(0, width);
  reflOverrideH_ = std::max(0, height);
  reflOverrideForce_ = forceEveryFrame;
  reflOverrideHasWaterY_ = std::isfinite(fixedWaterY);
  reflOverrideWaterY_ = reflOverrideHasWaterY_ ? fixedWaterY : 0.0;
  if (planarRefl && reflOverrideW_ > 0 && reflOverrideH_ > 0) {
    planarRefl->resize(reflOverrideW_, reflOverrideH_);
    planarRefl->invalidate();
  }
}

void Game::clearWaterReflectionOverride() {
  reflOverrideW_ = 0;
  reflOverrideH_ = 0;
  reflOverrideForce_ = false;
  reflOverrideHasWaterY_ = false;
  reflOverrideWaterY_ = 0.0;
  reflSkipNextAfterMain_ = false;
  if (planarRefl) planarRefl->invalidate();
}

void Game::setCinemaShadowMapSize(int mapSize, double reach) {
  app.setShadows(std::clamp(mapSize, 512, 4096), std::max(60.0, reach));
}

void Game::refreshWaterReflectionNow(const Vector3& focus) {
  if (!outdoors || !planarRefl || !app.tiles || !app.camera) return;
  app.sky.follow(*app.camera, focus);
  app.renderer.setWorldOrigin(app.camera->position.x, app.camera->position.z);
  app.tiles->detailFor(app.camera->position.x, app.camera->position.z);
  app.camera->updateMatrixWorld(true);
  app.scene->updateMatrixWorld(true);
  const bool prevForce = reflOverrideForce_;
  reflOverrideForce_ = true;
  reflSkipNextAfterMain_ = false;
  updateWaterReflection();
  reflOverrideForce_ = prevForce;
  // Avoid a redundant duplicate reflection pass inside App::onAfterMainRender on this exact frame.
  reflSkipNextAfterMain_ = true;
}

void Game::updateWaterReflection() {
  if (reflSkipNextAfterMain_) {
    reflSkipNextAfterMain_ = false;
    return;
  }
  if (!outdoors || !planarRefl || !app.tiles || !app.camera) return;
  if (!outdoors->water.enabled()) {
    if (waterReflActive_) {
      outdoors->water.uniforms.uFsWtrSkip->value = 0.0;
      outdoors->water.setReflection(nullptr, Matrix4(), false);
      outdoors->water.setGpuSimulation(nullptr, nullptr, Vector4(), nullptr, Vector4(), nullptr, Vector4(), false);
      waterReflActive_ = false;
    }
    return;
  }
  if (reflOverrideHasWaterY_) {
    reflWaterY_ = reflOverrideWaterY_;
    reflHaveWater_ = true;
  } else {
    const Vector3 camPos = app.camera->position;
    const bool moved = std::hypot(camPos.x - reflSearchX_, camPos.z - reflSearchZ_) > 6.0;
    if (moved || !reflSearched_ || time - reflSearchTime_ > 0.75) {
      reflSearched_ = true;
      reflSearchX_ = camPos.x;
      reflSearchZ_ = camPos.z;
      reflSearchTime_ = time;
      double y = 0.0;
      // Only pay for a planar water reflection when water is near enough to show
      // visible mirrored scene details (bridge, trees, banks); distant or dry
      // sectors skip the offscreen pass entirely (< 0.01 ms).
      if (app.tiles->waterSurfaceNear(camPos.x, camPos.z, 130.0, y)) {
        // Smooth small hop between shoreline samples (river level is nearly flat per tile).
        reflWaterY_ = reflHaveWater_ ? reflWaterY_ + (y - reflWaterY_) * 0.5 : y;
        reflHaveWater_ = true;
      } else {
        reflHaveWater_ = false;
      }
    }
  }
  if (!reflHaveWater_) {
    if (waterReflActive_) {
      outdoors->water.uniforms.uFsWtrSkip->value = 0.0;
      outdoors->water.setReflection(nullptr, Matrix4(), false);
      outdoors->water.setGpuSimulation(nullptr, nullptr, Vector4(), nullptr, Vector4(), nullptr, Vector4(), false);
      planarRefl->invalidate();
      waterReflActive_ = false;
    }
    return;
  }
  const bool ultra = settings.quality == "ultra" || settings.quality == "nomercy" ||
                     (settings.quality == "custom" && settings.graphics.water && settings.graphics.vehicleDetail);
  if (reflOverrideW_ > 0 && reflOverrideH_ > 0) {
    planarRefl->resize(reflOverrideW_, reflOverrideH_);
    planarRefl->minIntervalSeconds = 0.0;
    planarRefl->halfFloat = true;
    planarRefl->maxFar = 0.0;
    planarRefl->smallCull = 0.0;
  } else {
    // Resolution & cost-control tier: Ultra/NoMercy 768x480 HDR; High 512x320 RGBA8 @ <=30 Hz with tight culling.
    planarRefl->setTier(ultra ? SierraPlanarReflection::Tier::Ultra : SierraPlanarReflection::Tier::High);
    planarRefl->minIntervalSeconds = ultra ? 0.016 : 0.033;
    planarRefl->halfFloat = ultra;
    planarRefl->maxFar = ultra ? 950.0 : 380.0;
    planarRefl->smallCull = ultra ? 0.010 : 0.024;
  }
  planarRefl->setTimeSeconds(time);
  const Vector3 sunDir = std::get<Vector3>(app.sky.uSunDir->value);
  (void)planarRefl->update(app.renderer, *app.scene, *app.camera, reflWaterY_, sunDir, reflOverrideForce_);
  if (planarRefl->ready()) {
    outdoors->water.setReflection(planarRefl->texture(), planarRefl->reflectionMatrix(), true);
    waterReflActive_ = true;
  }
  // Drive live 128x128 GPU Stockham FFT wave spectrum + capillary rain ripples on Ultra/NoMercy!
  if (ultra && !reflOverrideHasWaterY_) {
    if (!waterGpu) {
      waterGpu = std::make_unique<fs::sierra::gpu::SierraWaterGPU>(128, 256, 128, 256);
    }
    const double waterClock = std::get<double>(outdoors->water.uniforms.uFsWtrTime->value);
    waterGpu->spectrum.update(app.renderer, waterClock, 0.0);
    const double rainAmt = (outdoors->weather &&
                            (outdoors->weather->kind == "rain" || outdoors->weather->kind == "storm"))
                               ? std::clamp(outdoors->weather->intensity, 0.0, 1.0)
                               : 0.0;
    waterGpu->rain.update(app.renderer, waterClock, app.camera->position.x, app.camera->position.z, rainAmt);
    outdoors->water.setGpuSimulation(
        waterGpu->spectrum.gradientTexture(),
        nullptr, Vector4(1e5, 1e5, 0.0, 0.0),
        nullptr, Vector4(1e5, 1e5, 0.0, 0.0),
        waterGpu->rain.texture(), waterGpu->rain.area(),
        true);
  } else if (!reflOverrideHasWaterY_) {
    outdoors->water.setGpuSimulation(nullptr, nullptr, Vector4(), nullptr, Vector4(), nullptr, Vector4(), false);
  }
}

void Game::updateOutdoors(double dt, VehicleModel& model) {
  Outdoors* od = outdoors.get();
  if (!od) return;
  // the cab keeps the rain out: the vehicle's outline, as high as it is (the tram's and the aeroplane's cabs: none) –
  // a crane's cab, high up on its tower or turntable, round the eye (the loader crane is worked standing beside the truck)
  // the cab (or a tram/bus cabin while riding as a passenger) keeps the rain out
  const bool craneCab = ((crane && cameraMode == "cockpit" && def->kind != "loaderCrane") || footRiding()) && state != "replay";
  const bool inside = !craneCab && !walker && !aircraft && state != "replay";
  Object3D* shelter = craneCab ? static_cast<Object3D*>(app.camera.get()) : inside ? static_cast<Object3D*>(model.root.get()) : nullptr;
  if (shelter != shelterOf) {
    shelterOf = shelter;
    const Outline& o = def->outline;
    const double high = def->model == "car" ? 1.7 : def->model == "motorcycle" ? 0 : 3.6;
    if (craneCab) od->view.setShelter(app.camera.get(), Box3(Vector3(-1.6, -1.6, -1.6), Vector3(1.6, 1.6, 1.6)));
    else if (shelter && high > 0) od->view.setShelter(shelter, Box3(Vector3(-o.hw - 0.1, 0, -o.front - 0.1), Vector3(o.hw + 0.1, high, o.rear + 0.1)));
    else od->view.setShelter(nullptr);
  }
  const OnFoot* w = walker.get();
  const double x = w && walkerAway() ? w->x : mpos[0];
  const double z = w && walkerAway() ? w->z : mpos[2];
  od->update(dt, app.camera->position, Vector3(x, app.tiles->heightAt(x, z), z), {.weather = settings.weather, .season = settings.season, .weatherFx = settings.graphics.weatherFx},
             lanes.get());
  // (today's fuel prices round the player, where the settings hold a key of Tankerkönig)
  fuelPrices().key = settings.fuelKey;
  fuelPrices().refresh(x, z);
  ground->weatherGrip = od->grip;
  // (the road physics switched off in the arcade options: every surface as dry asphalt)
  ground->even = settings.evenRoads;
  ground->evenTerrain = settings.evenTerrain;
  // (bare winter crowns throw no full shadows: the trees' shadows go while they are bare)
  props->setShadows(settings.graphics.propShadows && !od->look.thinCrowns());
  // (2.7.0 lane trees: seasonal tinting on replaced tree models and impostors)
  props->treeModels.setSeason({od->season.spring, od->season.blossom, od->season.autumn, od->season.snow});
}

void Game::updateVisuals(double dt) {
  Vehicle& v = *vehicle;
  Controls& c = input->c;
  CarVisualState& s = visual;
  const double kmh = (tram ? tram->speed() : v.speed) * 3.6;
  // (a tram is not steered: no steering bar on the screen – the indicators choose the way at a switch)
  ui.toggleClass("rail", tram != nullptr);
  if (TramCab* cab = tram ? dynamic_cast<TramCab*>(&model()) : nullptr) {
    cab->setLever(tram->emergency ? -1.2 : tram->lever);
    // (the port's: the desk shows the tram's own instruments – render/tramdesk.h)
    cab->setDesk(TramDeskState{std::abs(kmh), tram->lever, tram->emergency, tram->wish, tram->doorsOpen, tram->panto, tram->pantoUp, tram->wired(), tram->hybrid(), tram->reverseGear, tram->doorInterlockWarn, tram->v.doorSide, static_cast<int>(tram->doorPhase)});
    cab->syncExperimentalRig(railActors ? railActors->playerRig() : nullptr);
  }
  s.speedKmh = std::abs(kmh);
  s.rpm = v.rpm;
  s.gear = v.spec.transmission == "automatic" ? (c.gear == 1 ? v.gear : c.gear) : v.gear;
  s.indicator = c.indicator;
  s.hazard = c.hazard;
  s.blinkOn = static_cast<long long>(std::floor(time * 3)) % 2 == 0;
  s.lowBeam = c.lowBeam;
  s.highBeam = beams->high(c.lowBeam, c.highBeam, input->flasher(), settings.beamAssist);
  s.handbrake = c.handbrake > 0.5;
  s.ignition = c.ignition;
  s.engineRunning = v.engineRunning;
  s.abs = v.absActive;
  s.seatbelt = c.seatbelt;
  s.automatic = v.spec.transmission == "automatic";
  s.showGear = settings.hudGear;
  s.odometerKm = v.odometer / 1000;
  s.steerWheel = v.steerWheelAngle;
  v.getWheelHeights(wheelY.data());
  for (int i = 0; i < 4; i++) {
    s.wheelSteer[i] = v.wheels[i].steer;
    s.wheelSpin[i] = v.wheels[i].spin;
    s.wheelY[i] = wheelY[i];
  }
  s.clutch = v.clutchPedal;
  s.brake = driver.brake;
  s.throttle = driver.throttle;
  s.handbrakeLever = c.handbrake;
  s.braking = driver.brake > 0.03;
  s.reversing = v.gear == -1;
  s.wiperLevel = 0;
  if (windscreen) {
    if (windscreen->mode == "intermittent") s.wiperLevel = 1;
    else if (windscreen->mode == "normal") s.wiperLevel = 2;
    else if (windscreen->mode == "fast") s.wiperLevel = 3;
    else if (input && input->washer()) s.wiperLevel = 2;
  }
  lastVisual = &s;
  VehicleModel& model = this->model();
  services->visual(s, model, dt);
  // (the aeroplane's model moves with the flight, in frame: planeVisual – it has no screen)
  const bool plane = def->model == "plane" && planeModel;
  if (!plane) model.update(s, dt, time);
  if (tuningKit && def->model == "car") tuningKit->update(s);
  // 3.0.0 (Pillar 5): Driving-school dual controls, seated instructor, rear examiner with checklist & optional animated driver IK
  if (def->model != "motorcycle" && def->kind != "pedestrian") {
    const bool isCar = def->model == "car";
    const bool prim = primitiveGraphics(settings.quality);
    CabinCrewState cs;
    cs.showDriver = settings.showDriver && !prim;
    cs.driverPresent = (walker == nullptr) && !opens.passenger();
    cs.hideDriverHead = (cameraMode == "cockpit") && (walker == nullptr) && doorT < 0 && !opens.passenger();
    cs.showDualControls = isCar && !prim;
    cs.showInstructor = isCar && !prim && !opens.passenger();
    cs.showExaminer = isCar && !prim && ((rules && rules->strict) || (lesson && (lesson->kind == "exam" || lesson->id == "bDrills")));
    cs.automatic = s.automatic;
    cs.seatbelt = s.seatbelt;
    cs.steerWheel = plane && flightControls ? (flightControls->aileron * 1.1) : s.steerWheel;
    cs.throttle = plane && aircraft ? flight.throttle : (tram ? std::max(0.0, tram->lever) : s.throttle);
    cs.brake = plane && flightControls ? flightControls->brake : (tram ? std::max(0.0, -tram->lever) : s.brake);
    cs.clutch = s.clutch;
    cs.gear = s.gear;
    cs.lookYaw = c.lookYaw;
    cs.lookPitch = c.lookPitch;
    cs.speed = plane && aircraft ? aircraft->ias() : (tram ? tram->speed() : v.speed);
    cs.faultCount = rules ? static_cast<int>(rules->log.size()) : 0;
    if (plane) planeModel->updateCrew(cs, dt, time);
    else model.updateCrew(def->model, cs, dt, time, isCar);
  }
  // the map on the vehicle's own screen, in the driver's seat – the corner map is hidden meanwhile (render/navscreen.ts)
  // (the port's, 2.1.3: the aeroplane's moving map on its panel is the map of the place too – 1.7.7 has a made-up picture there)
  // 2.7.3: Every PlayerCar owns its own VehicleScreen (via model.navScreen), so real cars with def.body (Passat B5 GP, Golf IV, ...)
  // draw the live satellite map onto their own screen and respond to ScreenTap clicks just like the driving-school compact!
  VehicleScreen* screen = plane ? planeModel->panelMap() : (model.navScreen ? model.navScreen : (&model == &car ? carScreen.get() : nullptr));
  const bool onScreen = screen && settings.mapOnScreen && cameraMode == "cockpit" && !walker && doorT < 0;
  // (a tap on the screen opens the big map – or, as the settings choose, brings the map back into the corner: ui/screentap.ts)
  if (!screenTap) screenTap = std::make_unique<ScreenTap>(app.canvas, app.camera, [this] { return settings.screenTap; }, [this] { openMap(); });
  ScreenTap& tap = *screenTap;
  tap.setScreen(onScreen && state == "drive" ? screen : nullptr);
  const bool peek = tap.peek && settings.screenTap == "minimap";
  if (screen) screen->setLive(onScreen && !peek);
  // (the aeroplane's shows more of the land below: it covers a kilometre in a quarter of a minute)
  if (onScreen && !peek) hud->screen = Hud::Screen{screen->canvas, [screen] { screen->drawn(); }, plane ? PLANE_MAP_ZOOM : 1.0};
  else hud->screen = std::nullopt;

  // sound
  const bool audioOn = !devTools || devTools->toggles().simAudio;
  double skid = 0;
  double rough = 1;
  for (const WheelState& w : v.wheels) {
    skid = std::max(skid, w.skid);
    rough = std::max(rough, w.grip < 0.75 ? 2.4 : 1.0);
  }
  if (audioOn) {
    AudioState a;
    a.rpm = v.rpm;
    a.load = v.engineLoad;
    a.engineRunning = v.engineRunning;
    a.starter = c.starter;
    a.speed = v.speed;
    a.skid = skid;
    a.indicatorOn = (c.indicator != 0 || c.hazard) && state == "drive";
    a.blinkOn = s.blinkOn;
    a.horn = c.horn;
    a.rough = rough;
    a.braking = driver.brake;
    a.parkingBrake = c.handbrake > 0.5;
    a.reversing = v.gear == -1;
    if (def->model == "bicycle") {
      a.rpm = 0;
      a.load = 0;
      a.engineRunning = false;
      a.starter = false;
      a.indicatorOn = false;
      a.blinkOn = false;
    }
    if (tram && !aircraft) {
      // the tram: its motors pulling or braking, the rails, the squeal in tight curves, the bell
      RailSample at;
      rail->net.sample(tram->v.path, tram->v.s, at);
      const double cap = at.cap;
      a = AudioState();
      a.rpm = 0;
      a.load = tram->powered() ? std::max(0.0, tram->lever) : 0;
      a.braking = tram->emergency ? 1 : std::max(0.0, -tram->lever);
      a.engineRunning = tram->powered();
      a.starter = false;
      a.speed = tram->speed();
      a.skid = 0;
      a.indicatorOn = c.indicator != 0 && state == "drive";
      a.blinkOn = s.blinkOn;
      a.horn = c.horn;
      a.rough = 1;
      a.curve = cap < 90 ? 1.1 / (cap * cap) : 0;
    }
    if (aircraft) {
      // the aeroplane: its engine and propeller, the wind, the stall warning
      const Aircraft& ac = *aircraft;
      a = AudioState();
      a.rpm = ac.rpm();
      a.load = flight.throttle;
      a.engineRunning = ac.engineRunning();
      a.starter = false;
      a.speed = ac.ias();
      a.skid = 0;
      a.indicatorOn = false;
      a.blinkOn = false;
      a.horn = false;
      a.rough = 1;
      a.airborne = !ac.onGround();
      a.stallWarning = ac.stallWarning();
      a.braking = flightControls->brake;
    }
    audio->update(a);
  }

  // the horns of the emergency vehicles on their calls (src/audio/siren)
  if (sirens && audioOn) sirens->update(audio->context(), audio->masterGain(), traffic->cars, *app.camera, cameraMode == "cockpit" && !walker, v.vel[0], v.vel[2]);

  // 3.0.0: enhanced procedural audio suite (W8/exhaust, wear/thermal, weather/wipers, off-road mud/ice/winch, crane idle-silence, 3D traffic pass-by)
  if (soundscape300 && audioOn) {
    const AudioContext actx = audio->context();
    const GainNode amaster = audio->masterGain();
    const bool closedInside = (cameraMode == "cockpit") && !walker;
    VehicleAudio300 va;
    va.rpm = v.rpm;
    va.maxRpm = v.spec.limiterRpm;
    va.load = v.engineLoad;
    va.speed = tram ? tram->speed() : (aircraft ? aircraft->ias() : v.speed);
    va.braking = driver.brake;
    va.gear = v.gear;
    va.automatic = s.automatic;
    va.engineRunning = v.engineRunning && def->model != "bicycle";
    va.starter = c.starter && def->model != "bicycle";
    va.inside = closedInside;
    va.doorOpen = (doorT >= 0) || opens.busy() || (busService && busService->doorsOpen) || (tram && tram->doorsOpen);
    va.handbrake = c.handbrake > 0.5;
    va.seatbelt = s.seatbelt;
    va.isCar = (def->model == "car");
    va.isHeavy = def->heavy;
    va.onFoot = (walker != nullptr) || (def->kind == "pedestrian") || (def->model == "bicycle");
    va.turboCapable = def->heavy || (def->model == "car");
    if (va.isCar) {
      const TuningSpec ts = TuningSpec::parse(settings.tuning);
      va.tuningEngine = ts.engine;
      va.tuningExhaust = ts.exhaust;
    }
    double maxBrkT = 35.0;
    double minPad = 1.0;
    for (int i = 0; i < 4; i++) {
      maxBrkT = std::max(maxBrkT, vehicleHealth.brakeTemp[static_cast<size_t>(i)]);
      minPad = std::min(minPad, vehicleHealth.brakePad[static_cast<size_t>(i)]);
    }
    va.maxBrakeTemp = maxBrkT;
    va.minBrakePad = minPad;
    va.coolantTemp = vehicleHealth.coolantTemp;
    va.fanHealth = vehicleHealth.fanHealth;
    va.fluidLeakCoolant = vehicleHealth.fluidLeakCoolant;
    va.clutchSlip = std::clamp(1.0 - v.clutchLock, 0.0, 1.0);
    const WeatherState& wnNow = weatherNow();
    va.rain = rainIntensity(wnNow);
    va.wiperLevel = s.wiperLevel;
    soundscape300->updateVehicle(actx, amaster, va, dt);

    if (!crane || !crane->operating || walker) {
      CraneAudio300 caOff;
      caOff.active = false;
      soundscape300->updateCrane(actx, amaster, caOff, dt);
    }

    OffroadAudio300 oa;
    if (offroad && offroad->active) {
      oa.active = true;
      oa.surface = static_cast<int>(offroad->dominantSurface);
      oa.speed = v.speed;
      oa.wheelSlip = skid;
      oa.rutDepth = offroad->maxRutDepth;
      oa.waterDepth = offroad->currentWaterDepth;
      oa.winchAttached = offroad->winch.attached;
      oa.winchTensionN = offroad->winch.currentTensionN;
      oa.diffLock = v.diffLock;
      oa.lowRange = v.lowRange;
      oa.inside = closedInside;
      if (offroad->iceCracksTotal > lastIceCracks) {
        soundscape300->playIceCrack(0.85);
        lastIceCracks = offroad->iceCracksTotal;
      }
    } else {
      lastIceCracks = 0;
    }
    soundscape300->updateOffroad(actx, amaster, oa, dt);

    soundscape300->updateTraffic(actx, amaster, traffic->cars, *app.camera, closedInside, v.vel[0], v.vel[2]);
  }

  // HUD
  if (state != "drive") return;
  const std::string& lang = settings.lang;
  const RuleContext& ctx = rules->context;
  const NavHint& h = nav->hint;
  std::string navText;
  Demo* demo = this->demo.get();
  if (nav->busy() && ((lesson && lesson->kind != "basics") || demo)) {
    const std::string what = h.what == "navRoundabout" ? tr("navRoundabout", lang, {{"n", h.n}}) : tr(h.what, lang);
    if (h.what == "navFollow" || h.dist < 0) navText = tr("navFollow", lang);
    else if (h.dist < 35) navText = tr("navNow", lang, {{"what", what}});
    else navText = tr("navIn", lang, {{"d", jsRound(h.dist / 10) * 10}, {"what", what}});
    speak(h.what, h.dist, navText);
    // § 9 StVO: get in lane in good time – the route goes on from a particular lane
    if (h.lane != 0) navText += " – " + tr(h.lane < 0 ? "laneLeft" : "laneRight", lang);
  } else if ((lesson && lesson->kind == "basics") || task || drill) navText = lessonLine;
  else if (lesson && lesson->kind == "bus") navText = lessonLine + " · " + busNav;
  std::string tip = time < tipUntil ? tipText : "";
  // on a touch screen the tip says what to tap – and is itself the button for it
  std::string tipAction;
  const bool touch = inputMode == "touch";
  const auto say = [&](const std::string& key, const std::string& action) {
    tip = tr(touch ? key + "Touch" : key, lang);
    tipAction = action;
  };
  // the bus on a line: the doors at the stop, the people, the indicator to pull out
  if (tip.empty() && busService && v.engineRunning) {
    const BusStopsHere here = busStopsHere();
    if (busService->doorsOpen && busService->passengers() > 0) tip = tr("tramPassengers", lang, {{"n", busService->passengers()}});
    else if (busService->doorsOpen) say("tramCloseDoors", "KeyG");
    else if (busService->atStop(here.front, here.stops, v.speed)) say("tramOpenDoors", "KeyG");
  }
  if (tip.empty()) {
    if (!v.engineRunning) {
      bool stalledNow = false;
      for (const Violation& x : rules->log)
        if (x.id == "stall" && time - x.time < 6) {
          stalledNow = true;
          break;
        }
      say(stalledNow ? "engineStalled" : "startEngine", "Enter");
    } else if (!c.seatbelt && std::abs(kmh) < 5) say("fastenBelt", "KeyB");
    // (the handbrake on with a gear in: said before the throttle is pressed against it)
    else if (c.handbrake > 0.5 && (c.throttle > 0.1 || (s.automatic ? c.gear == 1 || c.gear == -1 : v.gear != 0))) say("releaseHandbrake", "Space");
    else if (c.throttle > 0.1 && std::abs(kmh) < 2 && (s.automatic ? c.gear == -2 || c.gear == 0 : v.gear == 0)) say(s.automatic ? "selectDrive" : "selectGear", "KeyE");
    else {
      Lane* lane = currentLane();
      if (lane && lane->to->ctrl == CTRL_MAP_END && lane->len - laneFront() < 120) {
        tip = tr("offMap", lang);
        // (issue #4 item 10: at the map's edge, ask whether to keep driving into the region that lies next)
        edgeCheck();
      } else if (!ctx.onRoad && std::abs(kmh) < 3 && time - lastGood.t > 6) say("resetHint", "KeyT");
    }
  }
  const std::string gearText =
      s.automatic ? (c.gear == -2 ? "P" : c.gear == -1 ? "R" : c.gear == 0 ? "N" : "D" + std::to_string(v.gear)) : v.gear == -1 ? "R" : v.gear == 0 ? "N" : std::to_string(v.gear);
  // driving against the handbrake: the lamp flashes and a chime sounds (once per attempt)
  const bool hbWarn = c.handbrake > 0.5 && v.engineRunning && (c.throttle > 0.1 || std::abs(kmh) > 3);
  if (hbWarn && !hbWarned) audio->click("chime");
  hbWarned = hbWarn;
  HudState hs;
  hs.speedKmh = kmh;
  hs.rpm = v.rpm;
  // (the bar is full a little above the limiter: 7000 for the car as before)
  hs.rpmMax = v.spec.limiterRpm * 1.077;
  hs.gear = gearText;
  hs.limit = ctx.limit;
  hs.limitWhen = ctx.limitWhen;
  hs.zone = ctx.zone;
  hs.junction = ctx.junction;
  hs.navText = navText;
  hs.navSub = task || drill ? taskSub : lesson && lesson->kind != "basics" ? lessonLine : ctx.roadName;
  hs.navArrow = h.arrow;
  hs.navActive = (lesson || demo) && h.dist >= 0 && h.what != "navFollow" && h.what != "routeDone";
  hs.tip = tip;
  hs.tipAction = tipAction;
  // (the truck's instruments stand far away at the foot of its windscreen: the strip stays)
  // (on foot there is nothing to read off a dashboard)
  hs.showDash = cameraMode != "cockpit" || def->dash;
  hs.onFoot = walker != nullptr;
  // (the autopilot drives by itself: a stop button is offered to take over)
  hs.autopilotDriving = autopilotDriving();
  // (2.7.0 / 2.7.2: semi-autopilot status pill + zoomed schematic trajectory radar)
  hs.semiAutoText = semiAutoBadgeText;
  hs.semiAutoActive = semiAutoAssisting;
  hs.semiAutoState = (!semiAutoBadgeText.empty() && semiAuto) ? &semiAuto->state() : nullptr;
  if (semiAutoGuide && (state != "drive" || semiAutoBadgeText.empty())) semiAutoGuide->hide();
  // (2.7.0: live 3D engine & gearbox cutaway PiP frame & telemetry header)
  hs.drivetrainVisible = drivetrainView && drivetrainView->visible() && !drivetrainBadgeText.empty();
  hs.drivetrainText = drivetrainBadgeText;
  hs.drivetrainW = drivetrainW;
  hs.drivetrainH = drivetrainH;
  // (the reminder of the keys is the car's: not for the tram – its lesson says how it is driven – nor for the
  // aeroplane, whose keys the tip line names)
  hs.noKeyHints = tram != nullptr || aircraft != nullptr;
  // (the port's – issue #1: the tram shows its controller, not a car's gears, belt, engine speed and buttons;
  //  "Turn around" is greyed out where F3 would do nothing)
  hs.rail = tram != nullptr;
  hs.turnable = canTurnAround();
  hs.indicator = c.indicator;
  hs.hazard = c.hazard;
  hs.blinkOn = s.blinkOn;
  hs.handbrake = c.handbrake > 0.5;
  hs.handbrakeWarn = hbWarn;
  hs.seatbelt = c.seatbelt;
  hs.engineOn = v.engineRunning;
  hs.lights = c.lowBeam;
  hs.points = rules->points();
  // --- v223/b (issue #6 item 2): the score says how long the drive has taken, and a click on it plays the replay ---
  hs.driveSecs = time - startTime;
  if (const bool canReplay = recorder.frames.size() > 30; canReplay != (hud->onScoreReplay != nullptr)) hud->onScoreReplay = canReplay ? std::function<void()>([this] { replayFromScore(); }) : nullptr;
  // --- end v223/b ---
  hs.faults = static_cast<int>(std::count_if(rules->log.begin(), rules->log.end(), [](const Violation& x) { return x.severity != "hint"; }));
  hs.x = mpos[0];
  hs.z = mpos[2];
  hs.yaw = v.yaw;
  if (demo) {
    // a drive to places or a tour: where it goes – and, when the car drives by itself, what the
    // driver is doing just now and why
    if (navText.empty()) hs.navText = !ctx.roadName.empty() ? ctx.roadName : tr(demo->active ? "demo" : "free", lang);
    const auto km = [&](double m) { return formatUnit(std::max(0.0, m) / 1000, Unit::Kilometer, lang, 1); };
    const std::string where = demo->tour ? tr("tourRunning", lang, {{"done", km(v.odometer - demo->tour->odo)}, {"total", km(demo->tour->metres)}})
                                         : tr("guideRunning", lang, {{"n", demo->index + 1}, {"max", demo->stops.size()}});
    hs.navSub = !demo->active            ? where
                : !demo->remark.empty() ? tr("demo." + demo->remark, lang)
                : demo->tour            ? where + " · " + tr("demoTakeOver", lang)
                                        : tr("demoRunning", lang, {{"n", demo->index + 1}, {"max", demo->stops.size()}});
  } else if (navText.empty() && !lesson) {
    hs.navText = !ctx.roadName.empty() ? ctx.roadName : tr("free", lang);
    hs.navSub = tr(touch ? "navSubTouch" : "navSubKeys", lang);
    hs.navArrow = 0;
  }
  // (later: a lesson watched: the instructor says what the car does – game.ts:7082)
  if (tram) tramHud(hs, touch);
  const OnFoot* w = walker.get();
  if (w) {
    footHud(hs, touch);
  } else if (doorT < 0 && !(demo && demo->active) && !task && (hs.tip.empty() || hs.tipAction == "Enter") && std::abs(kmh) < 1 && !v.engineRunning && c.handbrake > 0.5 &&
             v.odometer - startOdo > 30) {
    // standing, engine off, parking brake on: getting out is offered
    hs.tip = tr(touch ? "getOutHintTouch" : "getOutHint", lang);
    hs.tipAction = "KeyG";
  }
  if (!w && opens.passenger() && dynamic_cast<PlayerCar*>(&model) != nullptr && !opens.busy() && time >= tipUntil) {
    // a passenger: where one sits – and, the car standing, how to get out
    const bool out = std::abs(kmh) < 1 && !(demo && demo->active);
    hs.tip = opens.seatTip(touch, lang, out);
    hs.tipAction = out ? "KeyG" : "";
  }
  // --- 2.6 lane g --- (before a garage's door or a thing that opens: the tip line offers it – and is its button on a touch screen)
  if (state == "drive" && !opens.busy() && !(w && opens.walkHud(w, touch, lang, dynamic_cast<PlayerCar*>(&model) != nullptr))) openablesHud(*this, hs, touch);
  // --- 2.6 lane g: end ---
  // the buttons beside the person on foot: open, shut, get in (game/openplay.ts)
  // (later: !wrecked – game.ts:7212)
  const std::optional<WalkHud> near = w && state == "drive" && def->kind != "pedestrian" ? opens.walkHud(w, touch, lang, dynamic_cast<PlayerCar*>(&model) != nullptr) : std::nullopt;
  opens.buttons(ui, near ? near->buttons : std::vector<OpenButton>{}, [this](const std::string& id) {
    if (id == "enter") getIn();
    else opens.toggleAt(walker.get());
  });
  if (aircraft) {
    // flying: how fast through the air (the strip in km/h, the line in knots), how high, climbing or sinking
    const Aircraft& ac = *aircraft;
    const FlightAutopilot& ap = *flightAuto;
    hs.speedKmh = ac.ias() * 3.6;
    hs.rpm = ac.rpm();
    hs.rpmMax = 2800;
    hs.gear = std::to_string(flight.flaps * 10) + "°";
    hs.limit = 0;
    hs.zone = 0;
    hs.junction = std::nullopt;
    hs.navText = tr("flyStatus", lang,
                    {{"ias", jsRound(ac.ias() * 1.94384)}, {"alt", jsRound((ac.altitude() * 3.28084) / 10) * 10}, {"vs", jsRound((ac.verticalSpeed() * 196.85) / 50) * 50}});
    if (ap.engaged()) {
      // (on the runway there is no height to hold yet)
      const double alt = ap.state.targetAltitude, hdg = ap.state.targetHeading;
      // (the port's, 2.1.3: on the way to a place chosen, how far it still is – and the place on the maps, the course line to it)
      std::string what = tr(apPhaseKey(ap.state), lang);
      if (flyingTo) {
        hs.flyTarget = flyingTo;
        hs.flyRadius = FLY_ORBIT;
        const double km = std::hypot((*flyingTo)[0] - ac.pos.x, (*flyingTo)[1] - ac.pos.z) / 1000;
        if (ap.state.phase == "enroute" || ap.state.mode == "takeoff")
          what = tr("ap.enrouteKm", lang, {{"what", what}, {"km", formatUnit(km, Unit::Kilometer, lang, 1)}});
      }
      hs.navSub = tr("apStatus", lang,
                     {{"what", what},
                      {"alt", std::isfinite(alt) ? jsStr(jsRound((alt * 3.28084) / 50) * 50) : std::string("–")},
                      {"hdg", std::isfinite(hdg) ? padStart(jsStr(jsMod(jsRound(hdg), 360)), 3, '0') : std::string("–")}});
    } else hs.navSub = tr("flySub", lang, {{"t", jsRound(flight.throttle * 100)}, {"f", flight.flaps * 10}, {"rpm", jsRound(ac.rpm() / 10) * 10}});
    hs.navArrow = 0;
    hs.navActive = false;
    hs.tipAction = "";
    hs.tip = time < tipUntil ? tipText : ac.stallWarning() ? tr("flyStall", lang) : time - startTime < 20 ? tr(touch ? "flyHelpTouch" : "flyHelp", lang) : "";
  }
  // (watching a tram or bus: the corner map goes with it)
  if (watcher) {
    hs.x = watcher->at.x;
    hs.z = watcher->at.z;
    hs.yaw = watcher->at.yaw;
    // --- 2.6 lane c: riding a line – its course and stops on the corner map ---
    if (c26 && c26->ride) {
      hs.rideCourse = c26->ride->course;
      hs.rideColour = c26->ride->colour;
      hs.rideStops = c26->ride->stops;
      hs.rideNext = c26->ride->at.standing ? c26->ride->at.from : c26->ride->at.to;
    }
    // --- end 2.6 lane c ---
  }
  services->hud(hs, touch);
  // (on foot below the tower crane: the walker's place)
  if (crane) crane->hud(hs, touch, w ? std::optional<std::array<double, 2>>(std::array<double, 2>{w->x, w->z}) : std::nullopt);
  if (forklift) forklift->hud(hs, touch, w ? std::optional<std::array<double, 2>>(std::array<double, 2>{w->x, w->z}) : std::nullopt);
  // 3.0.0: Crash-Test / Off-Road / Racing-Drift live telemetry & component health alerts
  if (crashTest && crashTest->active) {
    hs.navText = crashTest->telemetryLine(vehicleHealth);
  } else if (offroad && offroad->active && vehicle) {
    hs.navText = offroad->statusLine(*vehicle);
    hs.navSub = offroad->missionComplete ? tr("offroadComplete", settings.lang)
                                         : "[ AWD · ] LOW · F10 DIFF · ; 0.9/2.4b · F9/Shift+F9 WINCH";
  } else if (racing && racing->active) {
    hs.navText = racing->hudTitle();
    hs.navSub = racing->hudSubtitle();
  }
  // 3.0.0: feed live online players into the HUD minimap and the racing/drift leaderboard
  if (online) {
    hs.onlineActive = online->session != nullptr;
    for (const net::Online::Other& pl : online->others()) {
      if (!pl.at) continue;
      HudState::RemotePlayer rp;
      rp.id = pl.id;
      rp.name = pl.name;
      rp.x = pl.at->x;
      rp.z = pl.at->z;
      rp.yaw = pl.at->yaw;
      rp.paint = pl.at->paint;
      rp.speedKmh = std::abs(pl.at->speed) * 3.6;
      hs.remotePlayers.push_back(std::move(rp));
    }
  }
  if (racing && racing->active) {
    hs.raceActive = true;
    hs.raceDrift = racing->kind == RaceKind::Drift;
    const std::vector<RaceStanding> table = racing->standings();
    const double leader = table.empty() ? 0.0 : table.front().metric;
    for (size_t i = 0; i < table.size(); i++) {
      const RaceStanding& r = table[i];
      HudState::RaceStandingItem item;
      item.name = r.isPlayer ? "You" : r.name;
      item.isPlayer = r.isPlayer;
      item.isRemote = r.isRemote;
      item.lap = r.lap;
      item.metric = r.metric;
      if (i == 0) item.deltaText = "LEAD";
      else if (hs.raceDrift) {
        const double gap = std::max(0.0, leader - r.metric);
        if (gap > 0.5) item.deltaText = "-" + std::to_string(static_cast<int>(std::lround(gap)));
      } else {
        const double gap = std::max(0.0, leader - r.metric);
        if (gap > 0.5) {
          char buf[24];
          std::snprintf(buf, sizeof buf, "+%.1fs", gap / 25.0);
          item.deltaText = buf;
        }
      }
      hs.raceStandings.push_back(std::move(item));
    }
  }
  if (hs.tip.empty() && !walker && !aircraft && !tram) {
    const auto alerts = vehicleHealth.activeAlerts();
    if (!alerts.empty()) {
      std::string msg = alerts[0];
      if (vehicleHealth.coolantTemp > 105.0) msg += " (" + std::to_string(static_cast<int>(std::lround(vehicleHealth.coolantTemp))) + "°C)";
      if (vehicleHealth.totalDamage > 0.15 || vehicleHealth.engineOverheatWarn || vehicleHealth.oilWarn) msg += " · T";
      hs.tip = msg;
      hs.tipAction = "KeyT";
    }
  }
  hs.health = (!walker && !aircraft && !tram && def->kind != "pedestrian") ? &vehicleHealth : nullptr;
  hud->update(hs, time);
  if (healthPanel) healthPanel->update(buildHealthTelemetry(), time);
}

void Game::speak(const std::string& what, double dist, const std::string& text) {
  if (!settings.voice || !speech.supported()) return;
  // announce each manoeuvre twice: early and right before it
  const std::string stage = dist < 0 ? "" : dist < 45 ? "now" : dist < 260 ? "soon" : "";
  const std::string key = what + ":" + stage + ":" + std::to_string(targetIdx);
  if (stage.empty() || what == "navFollow" || key == lastNavSpoken) return;
  lastNavSpoken = key;
  // (the voice, the text made speakable, the queue: audio/speech.ts)
  speech.say(text, settings.lang, settings);
}

/**
 * The free camera (before the flying one, and while watching – v223/b, issue #6 item 3): a place beside `centre`
 * that the player moves and turns; it goes along with `centre`, it does not turn with it.  `yaw0`: the way the
 * thing faces (the camera starts behind it), `long_`: a long one (it starts further back).
 */
void Game::freeCamera(Camera& cam, const Vector3& centre, double yaw0, bool long_) {
  cam.near = 0.3;
  cam.fov = 55;
  Fc& fc = this->fc;
  const Input::Cam& t = input->takeCam();
  if (!fc.ready) {
    // from where the camera is now, looking the way it looks
    fc.ready = true;
    fc.off.copy(cam.position).sub(centre);
    const Vector3& dir = cam.getWorldDirection(tmpV);
    fc.yaw = std::atan2(-dir.x, -dir.z);
    fc.pitch = std::asin(std::max(-1.0, std::min(1.0, dir.y)));
    // (from the driver's seat, or from nowhere in particular: start behind the car instead)
    if (fc.off.length() < 2.5 || fc.off.length() > 400) fc.ready = false;
  }
  if (!fc.ready || t.reset) {
    // behind the car, a little above it
    fc.ready = true;
    const double back = long_ ? 20 : 8;
    fc.off.set(std::sin(yaw0) * back, long_ ? 7 : 3.2, std::cos(yaw0) * back);
    fc.yaw = yaw0;
    fc.pitch = -0.28;
  }
  fc.yaw += t.yaw;
  fc.pitch = std::max(-1.5, std::min(1.3, fc.pitch + t.pitch));
  const double sy = std::sin(fc.yaw);
  const double cy = std::cos(fc.yaw);
  const double cp = std::cos(fc.pitch);
  const double sp = std::sin(fc.pitch);
  TileManager& tiles = *app.tiles;
  double ground = tiles.heightAt(centre.x + fc.off.x, centre.z + fc.off.z);
  if (std::isnan(ground)) ground = centre.y;
  // what a drag or a key moves it by grows with the height: metres near the ground, a block from high up
  const double reach = std::max(4.0, std::min(220.0, (centre.y + fc.off.y - ground) * 1.6 + 3));
  const double speed = (t.fast ? 4 : 1) * std::max(5.0, std::min(90.0, reach * 0.9));
  const double right = t.right * reach + t.keyRight * speed;
  const double fwd = t.fwd * reach + t.keyFwd * speed;
  const double dolly = t.dolly * reach;
  fc.off.x += cy * right - sy * fwd - sy * cp * dolly;
  fc.off.z += -sy * right - cy * fwd - cy * cp * dolly;
  fc.off.y += sp * dolly + t.keyUp * speed * 0.7;
  // it stays within the part of the map that is loaded around the car, and above the ground
  const double far = std::min(900.0, tiles.viewRadius * 0.7);
  const double hd = std::hypot(fc.off.x, fc.off.z);
  if (hd > far) {
    fc.off.x *= far / hd;
    fc.off.z *= far / hd;
  }
  ground = tiles.heightAt(centre.x + fc.off.x, centre.z + fc.off.z);
  if (std::isnan(ground)) ground = centre.y;
  fc.off.y = std::max(ground + 0.4, std::min(ground + 600, centre.y + fc.off.y)) - centre.y;
  cam.position.copy(centre).add(fc.off);
  camSnap = false;
  cam.quaternion.setFromEuler(Euler(fc.pitch, fc.yaw, 0, Euler::YXZ));
}

void Game::updateCamera(double dt) {
  {
    const double want = walker ? input->glanceYaw() : 0;
    footGlance += (want - footGlance) * (1 - std::exp(-dt * 8));
  }
  Camera& cam = *app.camera;
  // zooming the view (input/camzoom.ts): on foot and in the driver's seat – pinch, the wheel, + and −
  const bool zoomable = !watcher && !crane && doorT < 0 && !opens.blending() && (walker || cameraMode == "cockpit");
  input->viewZoom = zoomable;
  input->zoom.update(dt, settings.zoomRelease, zoomable);
  // --- 2.6 lane c: a scene played puts the camera (the developer's camera stands where the scene says) ---
  laneCamera(cam, dt);
  // --- end 2.6 lane c ---
  if (watcher) {
    watchCamera(cam, dt);  // (v223/b: the free camera too – game_watch.cpp)
    return;
  }
  // 2.2: the world editor's own camera
  if (state == "edit" && editorShell) {
    editorCamera(cam);
    return;
  }
  // the developer's view (?cam=… or devView()): a camera standing anywhere – for comparing the world with photos
  if (cameraMode == "dev") {
    cam.near = 0.15;
    cam.fov = devFov;
    cam.position.copy(free.pos);
    if (free.useQuaternion) {
      cam.quaternion.copy(free.quat);
    } else {
      cam.rotation.set(free.pitch, free.yaw, 0, Euler::YXZ);
    }
    cam.updateProjectionMatrix();
    return;
  }
  // (the aeroplane's model is kept beside the road vehicles': planeAdapter)
  const bool plane = def->model == "plane" && planeModel;
  Group& car = plane ? *planeModel->root : *model().root;
  Vehicle& v = *vehicle;
  const Controls& c = input->c;
  // the eye is always needed for the mirrors
  Vector3& lean = tmpV.set(-v.accLat * 0.004, 0, v.accLong * 0.005);
  lean.clampLength(0, 0.06);
  eyeWorld.copy(plane ? planeModel->eye : model().eye).add(lean).applyMatrix4(car.matrixWorld);
  // working a crane: from the operator's seat, or round the hook (game/craneplay.ts)
  if (CraneModel* cm = crane && !walker ? craneModel() : nullptr; cm && crane->camera(cam, cameraMode, c, dt, *cm)) {
    cam.updateProjectionMatrix();
    return;
  }
  if (footCamera(cam, dt)) return;
  // 3.0.0 Pro: Crash Destruction Inspector focus camera - smooth orbit around selected component in vehicle-local space.
  if (crashInspector && crashInspector->isInspecting() && crashInspector->focusCamera() && vehicle) {
    const Vector3 carWorldPos = car.position;
    const Quaternion carQuat(car.quaternion.x, car.quaternion.y, car.quaternion.z, car.quaternion.w);
    Vector3 targetWorld = crashInspector->cameraTargetLocal();
    targetWorld.applyQuaternion(carQuat).add(carWorldPos);
    const double dist = std::max(1.0, crashInspector->cameraTargetDistance());
    const int compNow = static_cast<int>(crashInspector->selectedComponent());
    const bool fresh = !crashInspectCamReady_ || compNow != crashInspectLastComp_;
    if (!crashInspectCamReady_) crashInspectOrbit_ = v.yaw + 0.65;
    if (!fresh) crashInspectOrbit_ += dt * 0.35;
    const double pitch = 0.32;
    Vector3 desired(targetWorld.x + std::sin(crashInspectOrbit_) * std::cos(pitch) * dist,
                    targetWorld.y + std::sin(pitch) * dist,
                    targetWorld.z + std::cos(crashInspectOrbit_) * std::cos(pitch) * dist);
    if (fresh) {
      cam.position.copy(desired);
      crashInspectCamReady_ = true;
      crashInspectLastComp_ = compNow;
    } else {
      const double alpha = 1.0 - std::exp(-dt * 12.0);
      cam.position.lerp(desired, alpha);
    }
    cam.near = 0.12;
    cam.fov = 50;
    cam.lookAt(targetWorld);
    cam.updateProjectionMatrix();
    return;
  }
  if (!crashInspector || !crashInspector->isInspecting()) crashInspectCamReady_ = false;
  if (cameraMode == "cockpit") {
    cam.near = 0.06;
    cam.fov = 60;
    cam.position.copy(eyeWorld);
    // looking over the shoulder also moves the head a little towards that side
    // (on a demonstration drive the head turns as the driver looks over the shoulder – not in a jerk)
    // (later: lessonWatch – game.ts:7372)
    const double want = demo && demo->active ? demo->look * 0.8 : 0;
    demoHead += std::max(-dt * 5, std::min(dt * 5, want - demoHead));
    // (a rider looks a little down the road: the instruments, the bar and the mirrors in view)
    PlayerBike* bike = dynamic_cast<PlayerBike*>(&model());
    PlayerBicycle* pb = bike ? nullptr : dynamic_cast<PlayerBicycle*>(&model());
    const double gaze = bike ? bike->gaze : pb ? pb->gaze : aircraft ? 0.17 : 0;
    tmpQ.setFromEuler(Euler(c.lookPitch - gaze, c.lookYaw + demoHead, 0, Euler::YXZ));
    cam.quaternion.copy(car.quaternion).multiply(tmpQ);
    if (bike || pb) {
      // the rider leans with the two-wheeler: the eye swings round the line where the tyres touch the road
      Quaternion bikeRoll;
      const double leanAng = bike ? bike->leaning() : pb->leaning();
      const Vector3& riderEye = bike ? bike->eye : pb->eye;
      bikeRoll.setFromAxisAngle(Vector3(0, 0, 1), -leanAng);
      eyeWorld.copy(riderEye).applyQuaternion(bikeRoll).applyMatrix4(car.matrixWorld);
      cam.position.copy(eyeWorld);
      cam.quaternion.copy(car.quaternion).multiply(bikeRoll).multiply(tmpQ);
    }
  } else if (cameraMode == "chase") {
    cam.near = 0.3;
    cam.fov = 55;
    // The camera circles a point above the car: the mouse (or a finger) turns it all the way
    // round and from road level up to a bird's view, the wheel changes the distance.
    // (With a trailer it circles the coupling – the middle of the combination – and looks from
    // higher up, so that the trailer does not hide the road and its end can be watched.)
    const bool long_ = def->long_;
    // (While reversing on the yard it looks down steeply on the trailer's axles: what matters is
    // where the trailer's end goes, and that lies behind.)
    const bool reversing = task && task->run->judge;
    const double lift = std::min(1.5, std::max(0.03, (reversing ? 1.05 : long_ ? 0.42 : 0.2) - c.lookPitch));
    // For multi-unit / trailer trams (43 m Beiwagen or 60 m double traction), step the chase target and zoom back
    // along the consist so the trailer or second unit is clearly visible in default third-person view.
    const double tramExtra = (tram && tram->v.consist) ? std::max(0.0, consistLength(*tram->v.consist) - 30.0) : 0.0;
    const double effZoom = c.lookZoom + tramExtra * 0.85;
    const double reach = effZoom * std::cos(lift);
    const double up = long_ ? 2.2 : 1.1;
    const double behind = reversing ? 9.5 : long_ ? (4.2 + tramExtra * 0.55) : 0;
    const double fx = car.position.x + std::sin(v.yaw) * behind;
    const double fz = car.position.z + std::cos(v.yaw) * behind;
    Vector3& back = tmpV.set(std::sin(c.lookYaw) * reach, up + effZoom * std::sin(lift), std::cos(c.lookYaw) * reach).applyAxisAngle(Vector3(0, 1, 0), v.yaw);
    // (the camera's place relative to the car is what is smoothed – not its place in the world: following a
    // moving point by a share of the way per picture left it trailing by more or less with every uneven
    // picture, a quick little zoom in and out while driving)
    if (camSnap) chaseOff.copy(back);
    else chaseOff.lerp(back, 1 - std::exp(-dt * 8));
    Vector3& target = camTarget.set(fx, car.position.y, fz).add(chaseOff);
    const double g = app.tiles->heightAt(target.x, target.z);
    if (!std::isnan(g)) target.y = std::max(target.y, g + 0.6);
    cam.position.copy(target);
    camSnap = false;
    cam.lookAt(fx, car.position.y + up, fz);
  } else if (cameraMode == "free" && flyFree()) {
    flyCamera(cam, dt);
  } else if (cameraMode == "free") {
    freeCamera(cam, car.position, v.yaw, def->long_);
  } else {
    cam.near = 0.2;
    cam.fov = 60;
    Free& f = free;
    const double speed = (keys.contains("ShiftLeft") ? 80 : 12) * dt;
    if (keys.contains("Numpad8")) f.pos.z -= speed;
    if (keys.contains("Numpad2")) f.pos.z += speed;
    if (keys.contains("Numpad4")) f.pos.x -= speed;
    if (keys.contains("Numpad6")) f.pos.x += speed;
    if (freeRelative) {
      cam.position.copy(f.pos).applyQuaternion(car.quaternion).add(car.position);
      tmpQ.setFromEuler(Euler(f.pitch, f.yaw, 0, Euler::YXZ));
      cam.quaternion.copy(car.quaternion).multiply(tmpQ);
    }
  }
  services->camera(cam);
  // (1 – nothing – unless the view is zoomed: only on foot and in the driver's seat)
  cam.fov = input->zoom.fov(cam.fov);
  cam.updateProjectionMatrix();
}

std::string Game::debugInfo() {
  Vehicle* v = vehicle.get();
  const auto fixed1 = [](double x) { return std::round(x * 10) / 10; };
  JsonWriter w;
  w.beginObject();
  w.key("state");
  w.string(state);
  w.key("tiles");
  w.number(static_cast<double>(app.tiles->tiles.size()));
  w.key("frames");
  w.number(frames);
  w.key("cars");
  w.number(traffic ? static_cast<double>(traffic->cars.size()) : 0);
  w.key("kmh");
  w.number(v ? fixed1(v->speed * 3.6) : 0);
  w.key("rpm");
  w.number(v ? std::round(v->rpm) : 0);
  w.key("pos");
  if (v) {
    w.beginArray();
    for (const double x : mpos) w.number(fixed1(x));
    w.endArray();
  } else {
    w.null();
  }
  w.key("faults");
  w.beginArray();
  if (rules)
    for (const Violation& x : rules->log) w.string(x.id);
  w.endArray();
  w.key("missingSigns");
  w.beginArray();
  if (signs)
    for (const std::string& m : signs->missing) w.string(m);
  w.endArray();
  w.key("calls");
  w.number(app.renderer.info.calls);
  w.key("tris");
  w.number(app.renderer.info.triangles);
  // --- 2.6 lane perf: each pass of the frame – [draw calls, triangles] of the screen's draws, its shadow map, the mirrors' ---
  w.key("passes");
  w.beginObject();
  for (const auto& [name, p] : {std::pair<const char*, const Renderer::Info::Pass*>{"main", &app.renderer.info.main},
                                {"shadow", &app.renderer.info.shadow},
                                {"offscreen", &app.renderer.info.offscreen}}) {
    w.key(name);
    w.beginArray();
    w.number(p->calls);
    w.number(p->triangles);
    w.endArray();
  }
  w.endObject();
  // --- lane perf: end ---
  w.key("reality");
  // 2.4 (lane r)
  if (reality) w.raw(reality->debugInfo().stringify());
  else w.null();
  // the road network that is loaded (it may come in pieces around the car), and whether the roads of the whole map are known
  w.key("roads");
  if (app.world) {
    w.beginObject();
    w.key("pieces");
    w.boolean(app.map->pieces);
    w.key("edges");
    w.number(static_cast<double>(app.world->allEdges.size()));
    w.key("nodes");
    w.number(static_cast<double>(app.world->allNodes.size()));
    w.key("whole");
    w.boolean(netIndex != nullptr);
    w.endObject();
  } else {
    w.null();
  }
  w.key("loading");
  w.beginObject();
  w.key("stuck");
  w.string(loadStuck);
  w.key("frameFailures");
  w.number(frameFailures);
  w.key("threads");
  w.number(threadPoolWorkers());
  w.key("inflightTiles");
  w.number(app.tiles ? static_cast<double>(app.tiles->inflightCount()) : 0);
  w.key("pendingTileBuilds");
  w.number(app.tiles ? static_cast<double>(app.tiles->pendingBuildCount()) : 0);
  if (app.map && app.map->pieces && spawn) {
    const MapLoader::ChunkDiag rdiag = app.map->diagnostics(spawn->x, spawn->z, 1500);
    w.key("roadReady");
    w.boolean(app.map->ready(spawn->x, spawn->z, 1500));
    w.key("roadProgress");
    w.number(fixed1(app.map->progress(spawn->x, spawn->z, 1500) * 100.0));
    w.key("roadChip");
    w.string(rdiag.chipDetail);
    w.key("roadWorkBatches");
    w.number(rdiag.workBatches);
    w.key("roadPending");
    w.beginArray();
    for (const std::string& ln : rdiag.pendingLines) w.string(ln);
    w.endArray();
  }
  if (app.tiles && spawn) {
    w.key("tilePending");
    w.beginArray();
    for (const std::string& ln : app.tiles->diagnosticLines(spawn->x, spawn->z, std::min(app.tiles->viewRadius, 650.0))) w.string(ln);
    w.endArray();
  }
  w.endObject();
  w.key("trip");
  if (demo) {
    w.beginObject();
    w.key("auto");
    w.boolean(demo->active);
    w.key("tour");
    w.number(demo->tour ? std::round(demo->tour->metres) : 0);
    w.key("route");
    w.number(nav->route ? static_cast<double>(nav->route->size()) : -1);
    w.key("left");
    w.number(nav->left());
    w.endObject();
  } else {
    w.null();
  }
  // 2.0: where a frame's time goes (ms a frame, averaged while driving)
  {
    const FrameTimes& f = frameTimes;
    const double n = f.frames > 0 ? f.frames : 1;
    w.key("ms");
    w.beginObject();
    for (const auto& [k, v] : std::initializer_list<std::pair<const char*, double>>{
             {"sim", f.sim}, {"visuals", f.visuals}, {"scene", f.scene}, {"mirrors", f.mirrors}, {"render", f.render}, {"total", f.total}}) {
      w.key(k);
      w.number(fixed1(v / n));
    }
    w.key("frames");
    w.number(f.frames);
    w.endObject();
  }
  // [issue 3 lane] 2.2.0: the stops of the map and what of them is built round the camera (TransitScene) – the
  // browser checks of tools/dev/shot.mjs read it: their names and the furniture each has
  w.key("transit");
  w.beginObject();
  w.key("stops");
  w.number(stops ? static_cast<double>(stops->places.size()) : -1);
  w.key("timetable");
  w.boolean(timetable != nullptr);
  w.key("tracks");
  w.number(rail ? static_cast<double>(rail->net.paths.size()) : -1);
  w.key("built");
  w.beginArray();
  if (transit)
    for (const TransitScene::BuiltStop& s : transit->built()) {
      w.beginObject();
      w.key("name");
      w.string(s.name);
      w.key("models");
      w.beginArray();
      for (const std::string& m : s.models) w.string(m);
      w.endArray();
      w.endObject();
    }
  w.endArray();
  w.endObject();
  w.endObject();
  return w.take();
}

/**
 * At the edge of the loaded map, ask whether to keep driving into the region that lies next
 * (issue #4 item 10).  Called from frameStep while the tip "the road runs out" shows (the lane's
 * `CTRL_MAP_END`): once per drive, only when the setting asks for it, and only when the index of
 * regions is there (offline: nothing is offered).  The next region is the one whose box holds the
 * point a little further on – the direction the car drives – and which is not the region loaded now.
 * "Yes" is the same jump as the big map's "Put the car here" (game/startat.h): the region is chosen,
 * a place just inside it is kept, the page reloads there.
 */
void Game::edgeCheck() {
  if (!settings.edgePrompt || edgeOffered) return;
  // (2.5, lane nm: a map made in the editor borders on no region)
  if (!newMapOfRegion(app.regionId).empty()) return;
  if (state != "drive") return;
  // (the index of regions is read once: null while it is being read, and after it failed)
  if (!edgeIndex.valid()) {
    edgeIndex = [](std::string base) -> Task<std::optional<RegionIndex>> { co_return co_await loadRegionIndex(std::move(base)); }(plat::locationBase());
    return;
  }
  if (edgeIndex.done() && !edgeIndex.get()) return;   // (offline or unreadable: never offer)
  if (!edgeIndex.done()) return;                      // (still being read: next frame)
  const std::optional<RegionIndex>& index = edgeIndex.get();
  if (!index) return;
  // where the car is and the way it drives (car nose points along (-sin(yaw), -cos(yaw)))
  const double x = mpos[0];
  const double z = mpos[2];
  const double yaw = vehicle ? vehicle->yaw : 0;
  const double nx = x - std::sin(yaw) * 60;
  const double nz = z - std::cos(yaw) * 60;
  const Region* next = regionAt(&*index, nx, nz);
  if (!next || next->id == app.regionId) return;         // (no region there, or the one already loaded)
  edgeOffered = true;
  if (!plat::confirm(tr("edgeAsk", settings.lang, {{"name", next->name}}))) return;
  // a place just inside the next region, the way the car drives (its own place if it is already there)
  SpawnJson here;
  here.name = tr("mapPlace", settings.lang);
  here.x = boxContains(next->box, nx, nz) ? nx : next->box[0] + (next->box[2] - next->box[0]) * 0.5;
  here.z = boxContains(next->box, nx, nz) ? nz : next->box[1] + (next->box[3] - next->box[1]) * 0.5;
  here.yaw = yaw;
  here.kind = "street";
  saveStartAt(next->id, here);
  settings.region = next->id;
  settings.regionAsked = true;
  saveSettings(settings);
  plat::reload();
}

void Game::syncCountryAt(double x, double z, bool announce) {
  std::string iso;
  if (app.mapSource && app.mapSource->isSeamless()) {
    iso = app.mapSource->countryAt(x, z);
  }
  if (iso.empty()) {
    std::string regCountry;
    if (edgeIndex.valid() && edgeIndex.done() && edgeIndex.get()) {
      if (const Region* r = regionById(&*edgeIndex.get(), app.regionId)) regCountry = r->country;
    }
    const std::string metaName = app.world ? app.world->json.meta.name : std::string();
    iso = inferCountryFromMeta(regCountry, app.regionId, metaName);
  }
  iso = normalizeCountryIso(iso);

  const bool changed = (iso != activeCountryIso);
  const bool firstForeign = (!countryAnnounced && iso != "DE");
  if (!changed && !firstForeign) {
    countryAnnounced = true;
    return;
  }

  activeCountryIso = iso;
  if (rules) rules->setCountry(iso);
  if (signals) signals->setCountry(iso);
  if (signs) signs->setCountry(iso);

  if (announce && hud) {
    const CountryRules& cr = countryRulesFor(iso);
    const std::string& lang = settings.lang;
    const std::string countryKey = std::string("country.") + cr.iso;
    const std::string translated = tr(countryKey, lang);
    const std::string countryLabel = (translated != countryKey && !translated.empty()) ? translated : std::string(cr.name);
    const std::string title = tr("border.welcome", lang, {{"country", countryLabel}, {"iso", cr.iso}});

    auto fmtLim = [&](double kmh) -> std::string {
      if (kmh <= 0.0) return tr("limitNone", lang);
      return std::to_string(cr.useMph ? kmhToPostedMph(kmh) : static_cast<int>(std::lround(kmh)));
    };
    std::string limits = fmtLim(cr.urbanKmh) + " / " + fmtLim(cr.ruralKmh) + " / ";
    if (std::abs(cr.expresswayKmh - cr.ruralKmh) > 1.0 && std::abs(cr.expresswayKmh - cr.motorwayKmh) > 1.0) {
      limits += fmtLim(cr.expresswayKmh) + " / ";
    }
    limits += fmtLim(cr.motorwayKmh) + (cr.useMph ? " mph" : " km/h");

    std::string detail = limits;
    if (cr.motorwayRainKmh > 0.0 && cr.motorwayRainKmh < cr.motorwayKmh) {
      detail += " · " + tr("border.rainLimit", lang, {{"v", fmtLim(cr.motorwayRainKmh)}});
    }
    if (cr.hasNightMotorwayLimit && cr.motorwayNightKmh > cr.motorwayKmh) {
      detail += " · " + tr("border.nightLimit", lang, {{"v", fmtLim(cr.motorwayNightKmh)}});
    }
    if (cr.flashingGreen) detail += " · " + tr("border.flashingGreen", lang);
    if (cr.daytimeLightsMandatory) detail += " · " + tr("border.lights247", lang);
    if (cr.leftHandTraffic) detail += " · " + tr("border.keepLeft", lang);
    detail += " · " + std::string(cr.trafficCode);

    hud->message(title, detail);
    if (changed && countryAnnounced && audio) audio->click("chime");
  }
  countryAnnounced = true;
}

}  // namespace fs
