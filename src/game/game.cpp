// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7 (the constructor, boot, the settings, the menu – game.ts:1 … 1952)
#include "game/game_openables.h"  // (2.6 lane g)
#include "game/game_placedpeds.h"  // (2.8.0: placed pedestrians)
#include "game/game_placedvehs.h"  // (3.0.0 Pillar 2: placed vehicles & cargo)
#include "game/game.h"
#include "world/newmap.h"  // (2.5, lane nm)
#include "net/online.h"
#include "game/roadsgone.h"

#include "world/fixedprices.h"
#include "world/fuelprices.h"
#include "world/mapexport.h"
#include "spatial/mappack.h"
#include "game/drillplay.h"
#include "game/beamplay.h"
#include "ui/mappacks.h"  // 2.4 (lane r)
#include "ui/versionpicker.h"  // 2.4 (lane r)
#include "ui/learn.h"
#include "engine/skidmarks.h"
#include "engine/debugdraw.h"
#include "game/releases.h"
#include "platform/perflog.h"
#include "ui/crashinspector.h"
#include "ui/devtools.h"
#include "ui/loading_details.h"
#include "render/drillyard.h"
#include "game/forkliftplay.h"
#include "render/forklift.h"
#include "game/weather.h"

#include <algorithm>
#include <cmath>
#include <exception>

#include "audio/audio.h"
#include "audio/speech.h"
#include "audio/siren.h"
#include "core/js.h"
#include "game/address.h"
#include "game/arcadedrive.h"
#include "ui/arcade.h"
#include "game/ce.h"
#include "game/clock.h"
#include "game/craneplay.h"
#include "game/timedtransit.h"
#include "game/faultlog.h"
#include "engine/flycam.h"
#include "game/yardtask.h"
#include "game/nav.h"
#include "game/lessonextra.h"  // (2.6 lane x: a lesson's pass conditions)
#include "net/netstats.h"
#include "game/releases.h"
#include "game/routepresets.h"
#include "game/spawncar.h"
#include "game/theorymode.h"
#include "game/track.h"
#include "geo/utm.h"
#include "i18n/index.h"
#include "i18n/keys.h"
#include "input/input.h"
#include "platform/frame.h"
#include "platform/plat.h"
#include "render/actors.h"
#include "render/carshapes.h"
#include "render/crane.h"
#include "render/drivetrainview.h"
#include "render/expvehicle.h"
#include "render/far.h"
#include "render/semiautoguide.h"
#include "render/grass.h"
#include "render/landmarks.h"
#include "render/pedlights.h"
#include "render/people.h"
#include "render/plane.h"
#include "render/props.h"
#include "render/levelcrossings.h"
#include "render/borderkpp.h"
#include "render/roadworks.h"
#include "render/airfield.h"
#include "render/trams.h"
#include "render/semitruck.h"
#include "render/signs.h"
#include "render/truck.h"
#include "render/weather.h"
#include "render/transit.h"
#include "render/wildlife.h"
#include "render/windscreen.h"
#include "render/yard.h"
#include "sim/airfield.h"
#include "sim/arrows.h"
#include "sim/autopilot.h"
#include "physics/flight.h"
#include "sim/autodriver.h"
#include "sim/semiauto.h"
#include "sim/clearlanes.h"
#include "physics/collision.h"
#include "editor/tools/collision.h"
#include "editor/tools/roadregen.h"  // (2.6 lane n)
#include "patch/assets.h"  // (2.3, editor B4)
#include "sim/emergency.h"
#include "sim/follow.h"
#include "sim/levelcrossing.h"
#include "sim/borderkpp.h"
#include "sim/narrowings.h"
#include "sim/nvv_live.h"
#include "sim/roadevents.h"
#include "sim/ground.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "physics/trailer.h"
#include "sim/vehicle/fleet.h"
#include "physics/vehicle/index.h"
#include "sim/wildlife.h"
#include "game/outdoors.h"
#include "game/startat.h"   // 2.0
#include "ui/stage.h"   // 2.0: startFromSpot
#include "ui/bigmap.h"
#include "game/takeover.h"
#include "ui/geoip.h"
#include "ui/healthpanel.h"
#include "ui/plateeditor.h"
#include "render/plate_editor.h"
#include "ui/hud.h"
#include "ui/pathdraw.h"
#include "ui/screentap.h"
#include "input/tiltsteer.h"
#include "input/touchstick.h"
#include "ui/worldtap.h"
#include "world/extrasigns.h"
#include "game/editor_baked.h"
#include "game/railedit.h"  // (2.4, lane t)
#include "spatial/far.h"
#include "world/netindex.h"
#include "world/routeoverlay.h"
#include "world/pedlights.h"
#include "world/regions.h"

namespace fs {

/** The motorcycle of each class has its own build (render/bike.ts): moped, 125, 35 kW, the big one. */
BikeVariant bikeVariant(const std::string& kind) {
  return kind == "moped" ? "moped" : kind == "motorcycle125" ? "light" : kind == "motorcycle35" ? "mid" : "big";
}

/** Which model a vehicle is drawn with: its kind of model – for a motorcycle, the build of its class. */
std::string modelKey(const VehicleDef& def) {
  if (!def.body.empty()) return "car:" + def.body;   // (2.6 lane cars: each real car its own model)
  if (def.model == "bicycle") return def.kind == "ebike" ? "bicycle:ebike" : "bicycle";
  return def.model == "motorcycle" ? "motorcycle:" + bikeVariant(def.kind) : def.model;
}

// ---- URLSearchParams ----

URLSearchParams::URLSearchParams(const std::string& search) {
  const std::string s = !search.empty() && search[0] == '?' ? search.substr(1) : search;
  for (const std::string& part : split(s, "&")) {
    if (part.empty()) continue;
    const size_t eq = part.find('=');
    const auto plain = [](std::string t) { return decodeURIComponent(replaceAll(std::move(t), "+", " ")); };
    if (eq == std::string::npos) list_.emplace_back(plain(part), "");
    else list_.emplace_back(plain(part.substr(0, eq)), plain(part.substr(eq + 1)));
  }
}

std::optional<std::string> URLSearchParams::get(const std::string& name) const {
  for (const auto& [k, v] : list_)
    if (k == name) return v;
  return std::nullopt;
}

bool URLSearchParams::has(const std::string& name) const {
  for (const auto& [k, v] : list_)
    if (k == name) return true;
  return false;
}

namespace {

/** the car's centre display, for the HUD to draw the map on */
class CarScreen : public VehicleScreen {
 public:
  explicit CarScreen(PlayerCar& car) : VehicleScreen(car.mapCanvas), car_(car) {}
  void drawn() override { car_.mapTexture->needsUpdate(); }
  void setLive(bool on) override { car_.setMapOnScreen(on); }
  Object3D* hitMesh() override { return car_.screenMesh(); }

 private:
  PlayerCar& car_;
};

/** the tiles as the ground under the wheels sees them (sim/ground.h) */
class TilesTerrain : public TerrainSource {
 public:
  explicit TilesTerrain(App& app) : app_(app) {}
  double heightAt(double x, double z) override { return app_.tiles->heightAt(x, z); }
  int coverAt(double x, double z) override { return app_.tiles->coverAt(x, z); }

 private:
  App& app_;
};

/** `Number(text)` of a part of the address (null: 0, as `Number(q.get(…) ?? 0)`) */
double numberOf(const std::optional<std::string>& text) { return text ? jsNumber(*text) : 0; }

/** "1,2,3".split(',').map(Number) */
std::vector<double> numbersOf(const std::string& text) {
  std::vector<double> out;
  for (const std::string& p : split(text, ",")) out.push_back(jsNumber(p));
  return out;
}

/** `list[i] ?? fallback` */
double at(const std::vector<double>& list, size_t i, double fallback) { return i < list.size() ? list[i] : fallback; }

}  // namespace

Game::Demo::Demo() = default;
Game::Demo::~Demo() = default;
Game::Demo::Demo(Demo&&) noexcept = default;
Game::Demo& Game::Demo::operator=(Demo&&) noexcept = default;

Game::Game(const dom::El& canvas, const dom::El& ui)
    : app(canvas),
      ui(ui),
      props(std::make_unique<PropRenderer>()),
      actors(std::make_unique<TrafficRenderer>()),
      carScreen(std::make_unique<CarScreen>(car)),
      pedHeads(std::make_unique<PedLightRenderer>()),
      far(std::make_unique<FarTerrain>()),
      collider(std::make_unique<SceneryCollider>()),
      audio(std::make_unique<GameAudio>()),
      arcadeDrive(std::make_unique<ArcadeDrive>()),
      faultLog(std::make_unique<FaultLog>()),
      path(std::make_unique<DrivenPath>()),
      showNewsOnce(newsDue(playedBefore())),
      fly(std::make_unique<FlyCam>()),
      flightAuto(std::make_unique<FlightAutopilot>()),
      flightAssist(std::make_unique<FlightAssist>(ASSIST_BEGINNER)),
      flightControls(std::make_unique<FlightControls>()),
      yardScene(std::make_unique<YardScene>()),
      drillScene(std::make_unique<DrillScene>()),
      beams(std::make_unique<BeamPlay>()),
      railActors(std::make_unique<RailActors>()),
      showRail(std::make_unique<RailActors>()),
      showPeople(std::make_unique<PeopleRenderer>(12)) {
  // (the learning modes' lesson log lists the basic tasks of class B: ui/learn.ts reads game/drills.ts DRILL_IDS)
  learnHooks.DRILL_IDS = [] { return DRILL_IDS; };
  // (the aeroplane's controls: throttle, elevator, aileron, rudder, flaps, trim, brake 0, no parking brake, the engine on – game.ts:435)
  flightControls->engineOn = true;
  grass = std::make_unique<GrassRenderer>();
  landmarks = std::make_unique<LandmarkRenderer>();
  landmarks->setSurfaceHeight([this](double x, double z) { return groundHeight(x, z); });
  landmarks->setProps(props.get());
  windscreen = std::make_unique<WindscreenView>();
  driver.steer = 0;
  driver.throttle = 0;
  driver.brake = 0;
  driver.clutch = 0;
  driver.handbrake = 1;
  driver.gear = 0;
  driver.ignition = true;
  driver.starter = false;
  visual.speedKmh = 0;
  visual.rpm = 0;
  visual.gear = 0;
  visual.indicator = 0;
  visual.hazard = false;
  visual.blinkOn = false;
  visual.lowBeam = false;
  visual.highBeam = false;
  visual.handbrake = true;
  visual.ignition = true;
  visual.engineRunning = false;
  visual.abs = false;
  visual.seatbelt = true;
  visual.fuel = 0.82;
  visual.automatic = false;
  visual.showGear = true;
  visual.odometerKm = 0;
  visual.steerWheel = 0;
  visual.wheelSteer = {0, 0, 0, 0};
  visual.wheelSpin = {0, 0, 0, 0};
  visual.wheelY = {0.316, 0.316, 0.316, 0.316};
  visual.clutch = 0;
  visual.brake = 0;
  visual.throttle = 0;
  visual.handbrakeLever = 1;
  visual.braking = false;
  visual.reversing = false;
  dom::window().on("keydown", [this](dom::Event& e) {
    if (plateEditorOpen()) return;
    if (const dom::El target = e.target()) {
      const std::string tag = target.get("tagName");
      if (tag == "INPUT" || tag == "SELECT" || tag == "TEXTAREA") return;
    }
    keys.insert(e.code);
  });
  dom::window().on("keyup", [this](dom::Event& e) {
    if (plateEditorOpen()) {
      keys.erase(e.code);
      return;
    }
    if (const dom::El target = e.target()) {
      const std::string tag = target.get("tagName");
      if (tag == "INPUT" || tag == "SELECT" || tag == "TEXTAREA") return;
    }
    keys.erase(e.code);
  });

  // --- 3.0.0 Pro: Engine DevTools & Profiler Suite (F11) + 3D DebugDraw ---
  devTools = std::make_unique<DevToolsPanel>(ui);
  debugDraw = std::make_unique<DebugDraw>();
  if (app.scene) app.scene->add(debugDraw->group());
  devTools->onRenderScaleChanged = [this](double s) {
    app.renderScale = s;
    app.resize();
  };
  devTools->onSunAutoChanged = [this](bool autoSun) {
    if (autoSun) {
      sunPlacedAt = -1;
      updateSun();
    }
  };
  devTools->onSunChanged = [this](double elev, double azim) {
    if (!devTools || devTools->toggles().sunAuto) return;
    app.sky.setSun(elev, azim);
    if (beams) beams->sunElevation = elev;
  };
  devTools->onResetAll = [this] {
    if (!devTools) return;
    app.renderScale = devTools->toggles().renderScale;
    app.resize();
    sunPlacedAt = -1;
    updateSun();
  };

  // --- 3.0.0 Pro: Frame-by-Frame & Per-Component Crash Destruction Inspector (F12 / Shift+F8) ---
  crashInspector = std::make_unique<CrashInspectorSession>();
  crashInspectorPanel = std::make_unique<CrashInspectorPanel>(ui, crashInspector.get(), [this] { return settings.lang; });
  crashInspectorPanel->onClose = [this] {
    if (crashInspector) crashInspector->exitInspectMode();
    if (crashInspectorBtn) {
      const bool show = crashTest && crashTest->active && crashInspector && crashInspector->frameCount() > 0 && !crashInspector->isInspecting();
      crashInspectorBtn.hidden(!show);
    }
  };
  crashInspectorBtn = dom::el("button", "crash-inspector-trigger", "Inspect Crash (F12)");
  crashInspectorBtn.type("button");
  crashInspectorBtn.title("Frame-by-frame Crash Destruction Inspector (F12 / Shift+F8)");
  crashInspectorBtn.hidden(true);
  crashInspectorBtn.style("position", "fixed");
  crashInspectorBtn.style("left", "14px");
  crashInspectorBtn.style("bottom", "14px");
  crashInspectorBtn.style("zIndex", "9100");
  crashInspectorBtn.style("pointerEvents", "auto");
  crashInspectorBtn.style("padding", "6px 10px");
  crashInspectorBtn.style("borderRadius", "8px");
  crashInspectorBtn.style("border", "1px solid rgba(94,148,212,0.5)");
  crashInspectorBtn.style("background", "rgba(11,17,26,0.88)");
  crashInspectorBtn.style("color", "#cfe4fa");
  crashInspectorBtn.style("fontSize", "12px");
  crashInspectorBtn.style("cursor", "pointer");
  crashInspectorBtn.onclick([this] { onAction("crashInspector"); });
  if (ui) ui.append(crashInspectorBtn);
}

Game::~Game() = default;

Task<void> Game::boot(URLSearchParams q) {
  App& app = this->app;
  // ?lang=xx chooses the language for this visit
  const std::optional<std::string> ql = q.get("lang");
  if (ql && !ql->empty() && std::any_of(LANGS.begin(), LANGS.end(), [&](const LangInfo& l) { return l.code == *ql; })) settings.lang = *ql;
  // the texts of the chosen language and the letters of the player's keyboard
  {
    Task<bool> langTask = loadLang(settings.lang);
    Task<void> keysTask = initKeyLabels();
    const bool ok = co_await langTask;
    co_await keysTask;
    if (!ok) settings.lang = "en";
  }
  applyLanguage();
  const std::string lang = settings.lang;
  // Stage-2 initial map boot screen with full-bleed Baunatal showcase backdrop matching #boot and drive loading.
  dom::El loading = dom::el("div", "overlay loading-screen map-boot-screen");
  {
    dom::El bg = dom::el("div", "load-bg");
    const loading::LoadingSlide& hero = loading::slideAt(0);
    dom::El img = dom::el("img", "load-slide is-active");
    img.setAttribute("src", hero.image);
    img.setAttribute("alt", hero.location);
    img.setAttribute("draggable", "false");
    bg.append(img, dom::el("div", "load-scrim"));
    loading.append(bg);
  }
  {
    dom::El top = dom::el("div", "load-top");
    dom::El brand = dom::el("div", "load-brand");
    brand.innerHTML("<span class=\"load-eyebrow\">" + loading::engineEyebrow() + "</span><h1>" + gameNameHtml(lang) + "</h1>");
    top.append(brand);
    loading.append(top);
  }
  dom::El content = dom::el("div", "load-content");
  dom::El panel = dom::el("div", "load-card");
  dom::El titleEl = dom::el("p", "load-stage", tr("loading", lang));
  dom::El substepEl = dom::el("p", "load-substep", "Stage 2/2 · Opening region & map index…");
  dom::El progressWrap = dom::el("div", "load-progress-wrap");
  dom::El barWrap = dom::el("div", "progress known");
  dom::El barFill = dom::el("i");
  barFill.style("width", "0%");
  barWrap.append(barFill);
  progressWrap.append(barWrap);
  dom::El statsRow = dom::el("div", "load-stats-row");
  dom::El pctEl = dom::el("b", "load-pct", "0 %");
  dom::El elapsedEl = dom::el("span", "load-elapsed", "00:00.0");
  dom::El bytesEl = dom::el("span", "load-bytes", "0 kB");
  statsRow.append(pctEl, elapsedEl, bytesEl);
  panel.append(titleEl, substepEl, progressWrap, statsRow);
  content.append(panel);
  loading.append(content);
  ui.append(loading);
  // how far it is: each step's share is reached when it is done – meanwhile the bar creeps on towards it
  struct Progress {
    dom::El bar;
    dom::El pct;
    dom::El elapsed;
    dom::El bytes;
    dom::El substep;
    std::string locale;
    double startedAt = plat::nowMs();
    double shown = 0;
    double from = 0.05;
    double to = 0.45;
    double since = plat::nowMs();
    /** the bar still creeps (the original's setInterval, until clearInterval) */
    bool creeping = true;
    void show(double p) {
      shown = std::max(shown, std::min(1.0, p));
      bar.style("width", jsStr(jsRound(shown * 100)) + "%");
      pct.textContent(jsStr(jsRound(shown * 100)) + " %");
      if (elapsed) elapsed.textContent(loading::formatElapsed((plat::nowMs() - startedAt) / 1000.0));
      if (bytes) bytes.textContent(formatBytes(downloaded(), locale));
    }
    void step(double done, double next, const std::string& label = "") {
      show(done);
      if (substep && !label.empty()) substep.textContent(label);
      from = done;
      to = next;
      since = plat::nowMs();
    }
  };
  const std::shared_ptr<Progress> progress = std::make_shared<Progress>();
  progress->bar = barFill;
  progress->pct = pctEl;
  progress->elapsed = elapsedEl;
  progress->bytes = bytesEl;
  progress->substep = substepEl;
  progress->locale = localeOf(lang);
  {
    // setInterval(…, 120)
    auto creep = std::make_shared<std::function<void()>>();
    std::weak_ptr<std::function<void()>> again = creep;
    *creep = [progress, again] {
      if (!progress->creeping) return;
      progress->show(progress->from + (progress->to - progress->from) * 0.9 * (1 - std::exp(-(plat::nowMs() - progress->since) / 2500)));
      if (auto f = again.lock()) plat::setTimeout([f] { (*f)(); }, 120);
    };
    plat::setTimeout([creep] { (*creep)(); }, 120);
  }
  progress->show(0.05);
  {
    std::exception_ptr failed;
    try {
      // (the first start: the region the player is in, from their IP – no permission asked;
      //  an explicit ?region= query parameter takes precedence over IP geolocation and stored settings)
      if (!q.get("region") || q.get("region")->empty()) co_await firstRegionByIp();
      std::optional<Region> region = co_await chosenRegion(q.get("region").value_or(""));
      // (2.2: the player's own patches of the world editor go into the map's set as it opens)
      app.ownPatches = [this](MapLoader& map, patch::PatchSet& set) { editorOwnPatches(map, set); };
      app.mapPackId = settings.mapPack;  // 2.4 (lane r): a map stored from files (world/mappack.h)
      co_await app.loadWorld(nullptr, std::move(region));
    } catch (...) {
      failed = std::current_exception();
    }
    // (on an error the message takes the screen: the bar stops)
    if (!app.world) progress->creeping = false;
    if (failed) std::rethrow_exception(failed);
  }
  progress->step(0.45, 0.75, "Stage 2/2 · Initializing road signs & weather…");
  World& world = *app.world;
  // Rural / Nordic regions (such as norwegen-gjesdal) may have spawns: [] in map.json.
  // Synthesize a rough fallback spawn inside the region's covered tiles & populated road chunks
  // so the drive and menu focus never default to (0, 0) outside the map.
  if (world.json.spawns.empty() && app.tiles) {
    const WorldMetaJson& meta = world.json.meta;
    const double midX = (meta.minX + meta.maxX) * 0.5;
    const double midZ = (meta.minZ + meta.maxZ) * 0.5;
    const auto placeRank = [](const std::string& kind) {
      if (kind == "city") return 0;
      if (kind == "town") return 1;
      if (kind == "village") return 2;
      if (kind == "suburb") return 3;
      if (kind == "hamlet") return 4;
      if (kind == "isolated_dwelling") return 5;
      if (kind == "locality") return 6;
      return 7;
    };
    const auto hasNearChunk = [&](double px, double pz, double radius) {
      if (!app.map || !app.map->pieces || !app.map->chunkGrid()) return true;
      const GridSet& cg = *app.map->chunkGrid();
      for (int cx = gridIndex(px - radius, CHUNK); cx <= gridIndex(px + radius, CHUNK); cx++) {
        for (int cz = gridIndex(pz - radius, CHUNK); cz <= gridIndex(pz + radius, CHUNK); cz++) {
          if (cg.has(cx, cz)) return true;
        }
      }
      return false;
    };
    const PlaceJson* bestPlace = nullptr;
    int bestRank = 99;
    double bestDist2 = JS_INF;
    for (const PlaceJson& pl : world.json.places) {
      if (!app.tiles->covers(pl.x, pl.z)) continue;
      if (!hasNearChunk(pl.x, pl.z, 2500)) continue;
      const int rk = placeRank(pl.kind);
      const double d2 = (pl.x - midX) * (pl.x - midX) + (pl.z - midZ) * (pl.z - midZ);
      if (rk < bestRank || (rk == bestRank && d2 < bestDist2)) {
        bestRank = rk;
        bestDist2 = d2;
        bestPlace = &pl;
      }
    }
    SpawnJson fb;
    fb.kind = "street";
    fb.rough = true;
    bool found = false;
    if (bestPlace) {
      fb.name = bestPlace->name.empty() ? meta.name : bestPlace->name;
      fb.x = bestPlace->x;
      fb.z = bestPlace->z;
      found = true;
    } else if (app.map && app.map->chunkGrid()) {
      const GridSet& cg = *app.map->chunkGrid();
      double bestD2 = JS_INF;
      for (int iz = cg.z0; iz < cg.z0 + cg.h; iz++) {
        for (int ix = cg.x0; ix < cg.x0 + cg.w; ix++) {
          if (!cg.has(ix, iz)) continue;
          const double cx = gridStart(ix, CHUNK) + CHUNK * 0.5;
          const double cz = gridStart(iz, CHUNK) + CHUNK * 0.5;
          if (!app.tiles->covers(cx, cz)) continue;
          const double d2 = (cx - midX) * (cx - midX) + (cz - midZ) * (cz - midZ);
          if (d2 < bestD2) {
            bestD2 = d2;
            fb.name = meta.name;
            fb.x = cx;
            fb.z = cz;
            found = true;
          }
        }
      }
    }
    if (!found && meta.maxX > meta.minX && meta.maxZ > meta.minZ && app.tiles->covers(midX, midZ)) {
      fb.name = meta.name;
      fb.x = midX;
      fb.z = midZ;
      found = true;
    }
    if (found) world.json.spawns.push_back(std::move(fb));
  }
  // If a stored last-start address belongs to a different region outside the loaded map, ignore it for this session.
  if (settings.lastStart.address && app.tiles && !app.tiles->covers(settings.lastStart.address->x, settings.lastStart.address->z)) {
    settings.lastStart.address.reset();
  }
  // the weather and the season: the tiles', the trees' and the far hills' materials learn them before the first tile is drawn
  {
    const SkyParts sky = skyParts(app.sky);
    outdoors = std::make_unique<Outdoors>(*app.scene, &sky, WEATHER_PARTICLES(settings.quality == "custom" ? "medium" : settings.quality));
  }
  outdoors->view.roadWater = settings.graphics.weatherFx;
  app.tiles->setMaterialHook([this](Material& m, TileMaterialKind k) {
    if (!outdoors) return;
    outdoors->patch(m, k == TileMaterialKind::Terrain ? "terrain" : k == TileMaterialKind::Ground ? "ground" : k == TileMaterialKind::Paint ? "paint"
                       : k == TileMaterialKind::Struct  ? "struct"
                                                        : "building");
  });
  props->setSeason([this](Material& m, TreeMaterialKind k) {
    if (outdoors) outdoors->patch(m, k == TreeMaterialKind::Deciduous ? "deciduous" : k == TreeMaterialKind::Evergreen ? "evergreen" : "orchard");
  });
  far->setSeason([this](Material& m) {
    if (outdoors) outdoors->patch(m, "far");
  });
  co_await plat::sleep(0);
  lanes = std::make_unique<LaneGraph>(world);
  signals = std::make_unique<SignalSystem>(world.signals, world.lightsOut);
  // (the green arrows of what is there already – a map in one piece; the pieces of a map in pieces get theirs as they come)
  markArrows(world, *lanes, *signals, world.allNodes);
  traffic = std::make_unique<Traffic>(world, *lanes, *signals);
  traffic->realCars = true;   // (2.6 lane cars: the real cars of the late 1990s among the traffic)
  // 3.0.2: live NVV real-time transit sync (polls HAFAS in real-clock mode over Kassel/Baunatal)
  nvvLive = std::make_unique<NvvLiveFeed>();
  nvvLive->onUpdate = [this] {
    if (state == "map" && bigMap && bigMap->isOpen()) bigMap->redraw();
  };
  // the buses of the lines with timetables come where and when their trips are (src/game/timedtransit.ts)
  {
    BusScheduleHost h;
    h.timetable = [this] { return timetable.get(); };
    h.source = [this] { return transitData(); };
    h.traffic = [this]() -> Traffic& { return *traffic; };
    h.nowMs = [] { return gameClock.ms(); };
    h.nvvLive = [this]() -> const NvvLiveFeed* { return nvvLive.get(); };
    h.realClock = [] { return gameClock.real(); };
    busTimes = busSchedule(std::move(h));
    traffic->busSchedule = busTimes.get();
  }
  // now and then an emergency vehicle on a call, police on patrol (src/sim/emergency; ?emergency=<s>: a call every <s> seconds)
  {
    const double every = jsNumber(q.get("emergency").value_or(""));
    emergencies = std::make_unique<Emergencies>(*traffic, std::isnan(every) ? 0 : every);
    traffic->emergency = emergencies.get();
  }
  sirens = std::make_unique<Sirens>();
  soundscape300 = std::make_unique<Soundscape300>();
  wildView = std::make_unique<WildView>();
  rules = std::make_unique<RuleMonitor>(world, *lanes, *signals, *traffic);
  nav = std::make_unique<Navigator>(*lanes);
  terrain = std::make_unique<TilesTerrain>(app);
  ground = std::make_unique<WorldGround>(world, *terrain);
  ground->landmarkGround = [this](double x, double z, double yRef, double baseY, GroundSample& out) {
    if (!landmarks) return false;
    LandmarkRenderer::GroundHit lh;
    if (!landmarks->sampleGround(x, z, yRef, baseY, lh)) return false;
    out.y = lh.y;
    out.nx = lh.nx;
    out.ny = lh.ny;
    out.nz = lh.nz;
    out.surface = lh.surface;
    return true;
  };
  collider->buildingRingSuppressed = [this](double x, double z) {
    return landmarks && landmarks->inCollisionReplacement(x, z);
  };
  destructibles = std::make_unique<DestructibleWorldSystem>();
  app.scene->add(destructibles->group);
  collider->discSuppressed = [this](double x, double z, double r) {
    const bool simJBeam = devTools ? devTools->toggles().simJBeam : true;
    return destructibles && effectiveDamageMode() == "realistic" && simJBeam &&
           !aircraft && !tram && (!def || def->kind != "pedestrian") && destructibles->ownsDiscAt(x, z, r);
  };
  if (landmarks) app.scene->add(landmarks->group);
  // driving through water: its depth for the wheels (game/wading.ts)
  wading = std::make_unique<Wading>(CoverSource{[this](double x, double z) { return this->app.tiles->coverAt(x, z); }, [this](double x, double z) { return this->app.tiles->heightAt(x, z); }});
  ground->waterDepth = [this](double x, double z) { return wading->depth.at(x, z); };
  app.scene->add(wading->group);
  // 3.0.0 WP3B: wire wading wake stamps into the Sierra Water Kelvin wake field,
  // and the post-main-render planar reflection pass into App::render.
  wading->onWake = [this](double x, double z, double dx, double dz, double speed, double depth) {
    if (outdoors) outdoors->water.pushWake(x, z, dx, dz, speed, depth);
  };
  planarRefl = std::make_unique<SierraPlanarReflection>();
  planarRefl->generateMipmaps = true;
  planarRefl->halfFloat = true;
  planarRefl->useDepthTexture = false;
  planarRefl->visibilityHook = [this](bool reflPass) {
    if (outdoors) outdoors->water.uniforms.uFsWtrSkip->value = reflPass ? 1.0 : 0.0;
    if (reflPass) {
      savedReflGrass_ = grass && grass->enabled();
      if (savedReflGrass_) grass->setEnabled(false);
      savedReflWadingVis_ = wading && wading->group ? wading->group->visible : true;
      if (wading && wading->group) wading->group->visible = false;
      savedReflSignalsVis_ = signalHeads && signalHeads->group ? signalHeads->group->visible : true;
      if (signalHeads && signalHeads->group) signalHeads->group->visible = false;
      savedReflLookVis_ = props && props->lookGroup ? props->lookGroup->visible : true;
      if (props && props->lookGroup) props->lookGroup->visible = false;
      savedReflParkedExpVis_ = props && props->parked.expGroup ? props->parked.expGroup->visible : true;
      if (props && props->parked.expGroup) props->parked.expGroup->visible = false;
      if (this->app.tiles) this->app.tiles->showFacadeDetail(false);
      if (props) props->treeModels.setReflectionMode(true);
      const bool ultraRefl = settings.quality == "ultra" || settings.quality == "nomercy";
      if (landmarks) landmarks->setReflectionMode(true, !ultraRefl);
    } else {
      if (landmarks) landmarks->setReflectionMode(false, true);
      if (props) props->treeModels.setReflectionMode(false);
      if (this->app.tiles) this->app.tiles->showFacadeDetail(true);
      if (props && props->parked.expGroup) props->parked.expGroup->visible = savedReflParkedExpVis_;
      if (props && props->lookGroup) props->lookGroup->visible = savedReflLookVis_;
      if (signalHeads && signalHeads->group) signalHeads->group->visible = savedReflSignalsVis_;
      if (savedReflGrass_ && grass) grass->setEnabled(true);
      if (wading && wading->group) wading->group->visible = savedReflWadingVis_;
    }
  };
  app.onAfterMainRender = [this] { updateWaterReflection(); };
  signs = std::make_unique<SignRenderer>(plat::locationBase() + "signs/", app.renderer.getMaxAnisotropy());
  // (and the signs the map was built without – with the rules of those with a time on them, by the game's clock)
  co_await signs->init();
  extraSigns = co_await loadExtraSigns(app.map);
  // (2.2, lane B: into each tile's list before its patches – a patch changes the game's own posts like any other)
  if (app.patches) {
    const std::shared_ptr<ExtraSigns> extra = extraSigns;
    if (extra) app.patches->gameSigns = [extra](const std::string& key, std::vector<SignPost>& posts) { extra->mergeInto(key, posts); };
    else app.patches->gameSigns = nullptr;
  }
  if (extraSigns) {
    timedRules = std::make_unique<TimedRules>(extraSigns->rules, [] { return gameNow(); });
    rules->timed = timedRules.get();
    // ("bei Nässe": while the road is wet – the weather of game/weather, real or chosen)
    timedRules->wet = [] { return weatherNow().wet > 0.3; };
  }
  progress->step(0.75, 0.98, "Stage 2/2 · Loading transit, services & menu…");
  signalHeads = std::make_unique<SignalRenderer>(world, signals.get());
  collider->add({.key = "signals", .rings = nullptr, .ringCounts = nullptr, .segments = nullptr, .discs = signalHeads->poles});
  if (destructibles) destructibles->syncSignals(signalHeads->spots);
  buildPedLights();
  // [stops lane] the stops, their furniture and their people (render/transit – game.ts:659)
  transit = std::make_unique<TransitScene>(world, [this](double x, double z, double yRef) { return footGround(x, z, yRef); });
  transit->terrainReady = [this](double x, double z) { return std::isfinite(this->app.tiles->heightAt(x, z)); };
  if (landmarks) landmarks->setTransit(transit.get());
  // the people on foot in the town (sim/pedestrians): posts and walls in their way, the stops they go to and get off at – and the hour of the game's clock in Kassel
  traffic->crowd->blocked = [this](double x, double y, double z, double r) { return collider->circleBlocked(x, y, z, r); };
  traffic->crowd->toStop = [this](const Walker& p) { return transit->join(p.x, p.y, p.z, p.colour); };
  transit->onAlight = [this](double x, double y, double z, int look) { return traffic->crowd->adopt(x, y, z, look); };
  traffic->crowd->standing = [this] {
    std::vector<Crowd::Spot> out;
    for (const PersonPose& p : transit->waiting()) out.push_back(Crowd::Spot{p.x, p.z});
    return out;
  };
  traffic->crowd->clock = [] { return berlinSeconds(gameNow()) / 3600; };
  // 2.7.0: wire live weather into pedestrian crowd & transit stops so rain umbrellas open in gameplay
  traffic->crowd->weather = []() -> std::optional<RainWeather> {
    const WeatherState& w = weatherNow();
    return RainWeather{.kind = w.kind, .intensity = w.intensity};
  };
  transit->rain = []() -> double {
    const WeatherState& w = weatherNow();
    return rainOf(RainWeather{.kind = w.kind, .intensity = w.intensity});
  };
  traffic->clockMs = [] { return gameNow(); };  // (2.6 lane n: a bus lane at times only)
  semiAuto = std::make_unique<SemiAutopilot>(*rules, traffic.get());
  semiAutoGuide = std::make_unique<SemiAutoGuide>();
  drivetrainView = std::make_unique<DrivetrainView>();
  actors->view = app.camera.get();
  if (actors->people) actors->people->view = app.camera.get();
  if (transit) transit->people.view = app.camera.get();
  railActors->view = app.camera.get();   // (2.6 lane perf: trams far off without doors and displays)
  actors->highOf = [this](int64_t id) { return beams->traffic.high(id); };
  airfieldView = std::make_unique<AirfieldRenderer>([this](double x, double z) { return groundHeight(x, z); },
                                                    [this](double x, double z) { return !std::isnan(this->app.tiles->heightAt(x, z)); });
  // fuel stations, car washes, the fuel in the tank, the loading of a truck (game/serviceworld.ts)
  {
    ServiceHost sh;
    sh.scene = app.scene.get();
    sh.collider = collider.get();
    sh.ui = ui;
    sh.map = app.map;
    sh.ground = [this](double x, double z) { return this->app.tiles->heightAt(x, z); };
    sh.onRoad = [this](double x, double z) { return this->app.world->surfaceAt(x, z, this->app.tiles->heightAt(x, z) + 1, hit); };
    sh.blocked = [this](double x, double z, double yaw) { return collider->blocked(x, this->app.tiles->heightAt(x, z), z, yaw, 0.2); };
    sh.lang = [this] { return settings.lang; };
    sh.message = [this](const std::string& t, const std::string& sub) { hud->message(t, sub); };
    sh.click = [this](const std::string& k) { audio->click(k); };
    sh.hideOverlay = [this] { hud->hideOverlay(); };
    // (2.2.0, issue #3 item 5: the station's own flag – the road's rules rest there, a collision still counts)
    sh.yard = &rules->site;
    sh.shadows = [this] { return settings.graphics.shadows != "off"; };
    services = std::make_unique<ServiceWorld>(std::move(sh));
  }
  services->dirtShown = settings.graphics.weatherFx;
  co_await services->load();
  spawnCars = makeSpawnCars();
  // (a tap on a vehicle: watch it, or get into a model of the test place – game/takeover.ts)
  tapPicker = std::make_unique<TapPicker>(app.canvas, app.camera, [this] { return pickBoxes(); }, [this](const PickTarget& t) { picked(t); });
  app.tiles->onTile([this](LoadedTile& tile, bool loaded) { onTile(tile, loaded); });
  app.scene->add(car.root, actors->group, railActors->group, signalHeads->group, pedHeads->group, far->group, airfieldView->group, yardScene->group);
  app.scene->add(markers->group, figure->group, drillScene->group, semiAutoGuide->group);
  // --- 2.6.13 lane trees: the trees drawn with an imported model (render/treemodels.h): their far level's pictures drawn once by the game's renderer ---
  app.scene->add(props->treeModels.group, props->parked.expGroup);
  if (landmarks) app.scene->add(landmarks->group);
  props->treeModels.renderer = &app.renderer;
  props->treeModels.phone = plat::matchMedia("(pointer: coarse)");
  // --- lane trees: end ---
  // (later: passengerView – game.ts:671)
  app.scene->add(transit->group);   // [stops lane]
  app.scene->add(showGroup, showRail->group, showPeople->group);
  // (later: explosion in the scene – game.ts:671)
  fadeEl = dom::el("div");
  fadeEl.className("fade");
  ui.append(fadeEl);
  if (world.json.yard) yardFrame.emplace(*world.json.yard);
  else yardFrame.reset();
  rail = std::make_unique<RailTraffic>(world.json.rails);
  // The road network may come in pieces around the car: lanes, traffic and signals follow it.
  followers = std::make_unique<MapFollowers>();
  followers->lanes = lanes.get();
  followers->traffic = traffic.get();
  followers->signals = signals.get();
  followers->changed = [this] { signalsDirty = true; };
  followers->rules = rules.get();
  followMap(*app.map, *followers);
  // (editor, 2.2: … and so do the game's own keepers of roads and lanes – game/roadsgone.h)
  followRoadsGone(*this);
  // (editor S2: after the lanes – the roads a patch changed, in the route planner's network)
  app.map->listen(MapListener{[this](const WorldChange& c) { editorRoadsCame(c); }, [](const WorldChange&) {}});
  {
    // (… and those that are there already: the pieces of the map read before the drive began)
    WorldChange there;
    for (Edge* e : world.allEdges) there.edges.push_back(e);
    editorRoadsCame(there);
  }
  // (the port's, 2.1.3 – issue #2 item 2) what keeps lanes or roads of the route forgets those of a piece of the map
  //  taken out: they are freed at the next piece taken out (world/lanes.h), and the HUD's map drew the route of
  //  the driving test from them – in its result and in the drives after it – long after its roads had gone.  In the
  //  browser that read trapped ("memory access out of bounds") in every picture: the 3D picture stood, the page's
  //  buttons worked (1.7.7's JavaScript keeps what is pointed to alive).
  app.map->listen(MapListener{.added = nullptr, .removed = [this](const WorldChange& c) { forgetRoads(c.edges); }});
  // the roadworks and demonstrations of the day: the traffic, the rules and the way planners know them; the map's pieces bring their zones
  roadEvents = std::make_unique<RoadEvents>(world, *lanes, *signals);
  // deer and wild boar at dusk where forests meet the country roads: the traffic brakes for them
  wildlife = std::make_unique<Wildlife>(WildHost{
      .sun = [this] { return beams->sunElevation; },
      .coverAt = [this](double x, double z) { return this->app.tiles->coverAt(x, z); },
      .heightAt = [this](double x, double z) { return this->app.tiles->heightAt(x, z); },
      .road = worldRoads(world),
  });
  traffic->wild = wildlife.get();
  // (?wildlife: at every forest by the road, to try it out)
  if (q.has("wildlife")) wildlife->chance = 1;
  app.scene->add(wildView->group);
  roadEvents->ready = [this](double x, double z, double r) { return !this->app.map->pieces || this->app.map->ready(x, z, r); };
  roadEvents->collider = collider.get();
  traffic->roadEvents = roadEvents.get();
  lanes->wayCost = routeFor.wayCost = [this](int w) { return roadEvents->wayCost(w); };
  app.map->listen(MapListener{[this](const WorldChange& c) { roadEvents->added(c); }, [this](const WorldChange& c) { roadEvents->removed(c); }});
  // the kerb build-outs narrowing the roads: their beds and beacons are solid (src/sim/narrowings)
  narrowCollide(*collider, world.allEdges, true);
  app.map->listen(MapListener{[this](const WorldChange& c) { narrowCollide(*collider, c.edges, true); }, [this](const WorldChange& c) { narrowCollide(*collider, c.edges, false); }});
  roadEvents->setTracks(&rail->net);
  levelCrossings = std::make_unique<LevelCrossings>(world, *traffic);
  levelCrossings->setRail(rail.get());
  traffic->levelCrossings = levelCrossings.get();
  signs->editPost = [this](const SignPost& p) { return levelCrossings->editPost(p); };
  // Chain landmark sign masks onto the level-crossing editor (preserving both).
  if (landmarks && signs) landmarks->attachSignRenderer(*signs);
  crossingView = std::make_unique<LevelCrossingRenderer>(audio.get());
  app.scene->add(crossingView->group);
  roadworks = std::make_unique<RoadworksRenderer>(audio.get());
  app.scene->add(roadworks->group);
  borderKpp = std::make_unique<BorderKppSystem>();
  borderKppView = std::make_unique<BorderKppRenderer>();
  app.scene->add(borderKppView->group);
  if (q.has("kpp-demo") || q.has("kppDemo")) {
    borderKppDemoPending = true;
    borderKppDemoId = q.get("kpp-demo").value_or(q.get("kppDemo").value_or(""));
    if (borderKppDemoId == "1" || borderKppDemoId == "true") borderKppDemoId.clear();
  }
  if (app.map->pieces) {
    // … then the roads of the whole map (some megabytes: on a connection that asks to save data only
    // once they are needed) and the railway tracks are read while the menu is up
    // (later: navigator.connection.saveData, which the host has no word for yet – game.ts:707)
    const bool saving = false;
    if (!saving || autoTour > 0 || !autoDemo.empty() || !autoMap.empty()) wantNet();
    if (app.mapSource && app.mapSource->isSeamless()) wantBackbone();
    [](Game* self) -> Task<void> { self->railsRead(co_await self->app.map->rails()); }(this).detach();
    // (air(): below, once the display is there)
    // the lines of the trams: which way they run and where they call (with the tracks, the departure boards know them)
    [](Game* self) -> Task<void> { self->linesRead(co_await self->app.map->lines()); }(this).detach();
    // the ground of the whole region, coarse: what lies beyond the tiles
    [](Game* self) -> Task<void> {
      const std::shared_ptr<const Bytes> buf = co_await self->app.map->far();
      std::optional<FarGround> f = buf ? parseFar(*buf) : std::nullopt;
      if (f) self->far->set(std::move(f));
    }(this).detach();
  }
  car.root->visible = false;
  progress->creeping = false;
  progress->show(1);
  loading.remove();

  hud = std::make_unique<Hud>(ui, settings, world);
  // (a place tapped on the menu's map becomes the next start: ui/stage.ts, which hud.ts calls directly)
  if (app.map->pieces) {
    // the airfields: drawn on the ground, firm under an aeroplane's wheels, and the ends of their runways to take off from
    // (2.0: asked for once the display is there, which is given the ends of the runways – game.ts:721 asks with the tracks)
    [](Game* self) -> Task<void> { self->airRead(co_await self->app.map->air()); }(this).detach();
    // the stops (their names, poles and platforms): the tram's start points in the menu, what is drawn at a stop
    // (2.0: asked for once the display is there, which is given the stops of the trams – game.ts:760 asks with the tracks)
    [](Game* self) -> Task<void> { self->stopsRead(co_await self->app.map->stops()); }(this).detach();
  }
  // (later: signalTimers – game.ts:781)
  input = std::make_unique<Input>(app.canvas, settings);
  input->setFreeMouseLook(settings.freeMouseLook, false);
  input->onAction([this](const Action& a) { onAction(a); });
  initPlateUi();
  hud->onStart = [this](const StartRequest& req) {
    begin(req.mode, req.spawn, false, req.address ? &*req.address : nullptr, req.stop ? &*req.stop : nullptr, req.runway ? &*req.runway : nullptr);
  };
  hud->onMenuPreview = [this](const MenuPreview* p) { setMenuPreview(p); };
  // [stops lane] the departure boards: what the timetables say leaves next (adjusted by live NVV delays when in real-clock mode)
  transit->departuresFor = [this](const std::string& name) -> std::optional<std::vector<DepartureRow>> {
    const Timetable* tt = timetable.get();
    if (!tt) return std::nullopt;
    const double nowMs = gameNow();
    const std::vector<Departure> list = departures(*tt, StopKey(name), serviceTime(nowMs), 4);
    if (list.empty()) return tt->calls.contains(name) ? std::optional<std::vector<DepartureRow>>(std::vector<DepartureRow>{}) : std::nullopt;
    const bool liveOn = gameClock.real() && nvvLive && nvvLive->fresh(nowMs);
    const std::vector<NvvLiveVehicle>* liveRaw = liveOn ? &nvvLive->rawVehicles() : nullptr;
    std::vector<DepartureRow> rows;
    for (const Departure& d : list) {
      double wait = d.wait;
      if (liveRaw) {
        for (const NvvLiveVehicle& lv : *liveRaw) {
          if (lv.hasRealtime && lv.kind == d.kind && lv.ref == d.ref && lv.delaySec != 0) {
            wait = std::max(0.0, wait + static_cast<double>(lv.delaySec));
            break;
          }
        }
      }
      DepartureRow r{d.ref, d.to, std::floor(wait / 60), std::nullopt};
      if (wait < 60) r.text = "sofort";
      rows.push_back(r);
    }
    return rows;
  };
  // [2.2.3 issue #6 item 1] … and the trams and buses of the game as they really run: when they leave, how late
  transit->liveTrips = [this] { return liveTrips(railSchedule.get(), rail.get(), busTimes.get(), traffic.get()); };
  hud->onResume = [this] { resume(); };
  hud->onReality = [this] { openReality(); };  // 2.4 (lane r)
  // the arcade mode: the world at another moment, the time faster while the autopilot drives (ui/arcade.h – 2.1.3: wired, issue #2 item 6)
  arcadeHost = std::make_unique<ArcadeHost>();
  arcadeHost->t = [this](const std::string& key, const TrParams& vars) { return tr(key, settings.lang, vars); };
  arcadeHost->locale = [this] { return localeOf(settings.lang); };
  arcadeHost->clockMs = [] { return gameClock.ms(); };
  arcadeHost->real = [] { return gameClock.real(); };
  arcadeHost->travelled = [] { return gameClock.travelled(); };
  arcadeHost->rate = [] { return gameClock.rate(); };
  arcadeHost->setTime = [this](std::optional<double> ms) {
    if (!ms) gameClock.reset();
    else gameClock.set(*ms);
    clockJumped();
  };
  arcadeHost->setRate = [this](double r) {
    const bool was = gameClock.real();
    gameClock.setRate(r);
    // (back at the real speed after only that: the world is at the real time again – the timetables catch up)
    if (gameClock.real() && !was) clockJumped();
  };
  arcadeHost->autopilot = [this] { return autopilotDriving(); };
  arcadeHost->seasons = [this] {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& [k, key] : SEASON_KEYS) out.push_back({k, tr(key, settings.lang)});
    return out;
  };
  arcadeHost->season = [this] { return settings.season; };
  arcadeHost->setSeason = [this](const std::string& v) {
    settings.season = v;
    saveSettings(settings);
  };
  arcadeHost->weathers = [this] {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& [k, key] : WEATHER_KEYS) out.push_back({k, tr(key, settings.lang)});
    return out;
  };
  arcadeHost->weather = [this] { return settings.weather; };
  arcadeHost->setWeather = [this](const std::string& v) {
    settings.weather = v;
    saveSettings(settings);
  };
  arcadeHost->arcadeDrive = [this] { return settings.arcadeDrive; };
  arcadeHost->setArcadeDrive = [this](bool v) {
    settings.arcadeDrive = v;
    saveSettings(settings);
  };
  arcadeHost->evenRoads = [this] { return settings.evenRoads; };
  arcadeHost->setEvenRoads = [this](bool v) {
    settings.evenRoads = v;
    saveSettings(settings);
  };
  // (2.1.3: and the fuel simulation – issue #2 item 8)
  arcadeHost->fuelSim = [this] { return settings.fuelSim; };
  arcadeHost->setFuelSim = [this](bool v) {
    settings.fuelSim = v;
    saveSettings(settings);
  };
  arcadeHost->close = [this] { resume(); };
  hud->arcade = arcadeHost.get();
  hud->arcadePanel = [](ArcadeHost& h) { return arcadePanel(h); };
  hud->onChangeVehicle = [this](const VehicleKind& kind) { changeVehicle(kind); };
  hud->onLiveLocation = [this] { toggleLiveGeo(); };
  // (later: hud.onNewVehicle, a new vehicle after one went up in flames – game.ts:848)
  hud->onArcade = [this] {
    pause();
    if (state == "pause") hud->showArcade();
  };
  hud->onCrashTest = [this] { openCrashTest(); };
  hud->onTuning = [this] { openTuning(); };
  hud->onOffroad = [this] { openOffroad(); };
  hud->onRacing = [this] { openRacing(); };
  hud->onHealth = [this] { openHealth(); };
  hud->onRepair = [this] {
    repairVehicle();
    resume();
    hud->message(tr("vehicleRepaired", settings.lang));
  };
  healthPanel = std::make_unique<HealthPanel>(ui, hud->hudRoot(), [this] { return settings.lang; });
  healthPanel->actions.repairTyres = [this] {
    vehicleHealth.repairTyres();
    tyresRepairedSinceImpact = true;
    healthModCache = vehicleHealth.modifiers();
    if (audio) audio->click("tick");
    healthPanel->forceRefresh(buildHealthTelemetry());
    hud->message(tr("health.repaired", settings.lang, {{"part", tr("health.repairTyres", settings.lang)}}));
  };
  healthPanel->actions.repairBrakes = [this] {
    vehicleHealth.repairBrakes();
    healthModCache = vehicleHealth.modifiers();
    if (audio) audio->click("tick");
    healthPanel->forceRefresh(buildHealthTelemetry());
    hud->message(tr("health.repaired", settings.lang, {{"part", tr("health.repairBrakes", settings.lang)}}));
  };
  healthPanel->actions.repairClutch = [this] {
    vehicleHealth.repairClutch();
    healthModCache = vehicleHealth.modifiers();
    if (audio) audio->click("tick");
    healthPanel->forceRefresh(buildHealthTelemetry());
    hud->message(tr("health.repaired", settings.lang, {{"part", tr("health.repairClutch", settings.lang)}}));
  };
  healthPanel->actions.repairCoolingAndOil = [this] {
    vehicleHealth.repairCoolingAndOil();
    coolingRepairedSinceImpact = true;
    healthModCache = vehicleHealth.modifiers();
    if (vehicle && !vehicle->engineRunning) vehicle->resetDrivetrain(true);
    if (audio) audio->click("tick");
    healthPanel->forceRefresh(buildHealthTelemetry());
    hud->message(tr("health.repaired", settings.lang, {{"part", tr("health.repairCoolingOil", settings.lang)}}));
  };
  healthPanel->actions.repairBodyAndSuspension = [this] {
    vehicleHealth.repairBodyAndSuspension();
    coolingRepairedSinceImpact = false;
    tyresRepairedSinceImpact = false;
    if (damageRig) damageRig->repair();
    healthModCache = vehicleHealth.modifiers();
    if (audio) audio->click("tick");
    healthPanel->forceRefresh(buildHealthTelemetry());
    hud->message(tr("health.repaired", settings.lang, {{"part", tr("health.repairBodySusp", settings.lang)}}));
  };
  healthPanel->actions.repairAll = [this] {
    repairVehicle();
    if (audio) audio->click("tick");
    healthPanel->forceRefresh(buildHealthTelemetry());
    hud->message(tr("vehicleRepaired", settings.lang));
  };
  hud->onGetOut = [this] {
    // (off the forklift, down from the tower crane: on foot beside it – game/forkliftplay.ts, craneplay.ts)
    if (!walker && (forklift || (crane && crane->type == "tower"))) {
      resume();
      if (forklift) forkliftDoor();
      else towerDoor();
      return;
    }
    if (walker || (demo && demo->active) || task || crane || forklift) return;
    // (later: the tram: standing, not driving by itself – out of the cab and on foot beside it – game.ts:865)
    if (std::abs(vehicle->speed) > 0.3) {
      resume();
      hud->message(tr("stopFirst", settings.lang));
      return;
    }
    resume();
    getOut();
  };
  hud->onPause = [this] { pause(); };
  // 2.1.2: a map problem reported from the picture (game_mapreport.cpp)
  hud->onMapReport = [this] { showMapReports(); };
  hud->loadAddresses = [this] { return loadAddresses(); };
  hud->onTeleport = [this](const AddressHit& hit) { teleportTo(hit); };
  makeReality();  // 2.4 (lane r): the reality view (game_reality.cpp)
  // 2.4 (lane r): the settings' part for a map stored from files (ui/mappacks.h)
  hud->mapPackSettings = [](Settings& s, const Hud::T& t, const std::string& locale) { return mapPackSettings(s, t, locale); };
  // 2.4 (lane r): playing an earlier version – "What's new" and the settings (ui/versionpicker.h)
  hud->playVersionButton = [](const std::string& version, const Hud::T& t) { return playVersionButton(version, t); };
  hud->versionSettings = [](const Hud::T& t, std::function<std::string(const std::string& iso)> when) { return versionSettings(t, std::move(when)); };
  hud->onQuit = [this] { toMenu(); };
  // 2.4 (lane m): the server – accounts, progress, playing together (game_online.cpp)
  makeOnline();
  hud->faultLog = faultLog.get();
  hud->onMap = [this] { openMap(); };
  hud->where = [this]() -> std::optional<AddressIndex::Near> {
    if (!vehicle) return std::nullopt;
    return AddressIndex::Near{mpos[0], mpos[2]};
  };
  hud->onDemo = [this] {
    // the aeroplane: its autopilot on (a demonstration flight from the runway, else holding height and heading) or off
    if (aircraft) {
      toggleFlightAuto();
      if (state == "pause") resume();
      return;
    }
    openMap();
    bigMap->plan();
  };
  hud->onFinish = [this] {
    if (state == "pause" && !lesson) finish(true);
  };
  // 2.1.3 (issue #2 item 5): the result of a drive the player ended – back into it, where it was
  hud->onContinue = [this] { continueDrive(); };
  // 2.1.3 (issue #2 item 10): a sign of the HUD tapped – what it means
  hud->onSignInfo = [this](const std::string& code) { showSignInfo(code).detach(); };
  {
    BigMapHost host;
    host.world = &world;
    host.lang = [this] { return settings.lang; };
    host.car = [this] { return BigMapHost::Car{mpos[0], mpos[2], mapFrom == "menu" ? (menuPreview ? menuPreview->yaw : 0) : vehicle->yaw}; };
    host.path = path.get();
    host.net = [this] { return netIndex.get(); };
    host.spotAt = [this](double x, double z) -> std::optional<SpawnJson> {
      if (settings.placeExact) return exactSpot(tr("mapPlace", settings.lang), x, z);
      return roadSpot(x, z, "", 160);
    };
    host.loadedArea = [this]() -> const std::vector<float>* { return mapFrom == "menu" ? nullptr : &spawnCars->area.outline(); };
    host.buildings = [this]() -> const Footprints* { return spawnCars ? &spawnCars->footprints : nullptr; };
    host.farGround = [this]() -> const FarGround* { return (far && far->data) ? &*far->data : nullptr; };
    host.canSpawnCar = [this](double x, double z) -> std::string { return !canSpawnCar(true) ? "no" : spawnCars->canPlaceAt(x, z) ? "ok" : "outside"; };
    host.spawnCar = [this](double x, double z) {
      closeMap();
      spawnCars->spawnAt(x, z);
    };
    host.canTeleport = [this] { return mapFrom != "menu" && !lesson && !crane; };
    host.canPlan = [this] { return !lesson && !crane; };
    host.teleport = [this](const SpawnJson& spot) {
      if (mapFrom != "menu") return teleportSpot(spot);
      hud->menuStartAt(spot);
      closeMap();
    };
    host.menu = [this] { return mapFrom == "menu"; };
    host.stops = [this]() -> const std::vector<StopSource>* { return &stopSources; };
    host.events = [this]() -> const std::vector<RoadEventInfo>* {
      if (!roadEvents) return nullptr;
      eventList = roadEvents->list();
      return &eventList;
    };
    host.emergencies = [this]() -> const std::vector<MapEmergency>* {
      emergencyList.clear();
      if (traffic)
        for (const TrafficCar* c : traffic->cars)
          if (c->em) emergencyList.push_back(MapEmergency{static_cast<int>(c->id), c->em->kind, c->em->call, c->x, c->z});
      return &emergencyList;
    };
    host.services = [this]() -> const std::vector<MapService>* {
      serviceList.clear();
      if (!services) return &serviceList;
      for (const svc::ServiceSite& sv : services->sites()) serviceList.push_back({.k = sv.k, .name = sv.name, .brand = sv.brand, .x = sv.x, .z = sv.z, .osm = sv.osm, .fuels = sv.fuels});
      return &serviceList;
    };
    host.fuelPrice = [](const MapService& sv, const std::string& fuel) -> BigMapHost::FuelPrice {
      // (2.2: a price a patch of the world editor set for the station holds before today's – world/fixedprices.h)
      if (const auto& fixedPrice = svc::fixedPriceHook())
        if (const std::optional<double> set = fixedPrice(sv.osm, sv.x, sv.z, fuel)) return BigMapHost::FuelPrice{*set, false};
      const std::optional<double> live = fuelPrices().priceAt(sv.x, sv.z, fuel);
      // (2.6 lane x: priceAt adds what a patch says on top of today's price too)
      return live ? BigMapHost::FuelPrice{svc::priceAt(sv.osm, sv.x, sv.z, fuel), true} : BigMapHost::FuelPrice{svc::priceAt(sv.osm, sv.x, sv.z, fuel), false};
    };
    host.priceSource = [] { return std::string(FUEL_PRICE_SOURCE.name) + ", " + FUEL_PRICE_SOURCE.licence; };
    host.watchPoint = [this](const BigMapHost::WatchPoint& what) { startPointWatch(WatchWhat{.kind = what.kind, .id = what.id, .ev = what.ev}); };
    host.personNear = [this](double x, double z) { return personNear(x, z, 60); };  // v223/b (issue #6 item 5)
    host.loadAddresses = [this] { return loadAddresses(); };
    host.addressesNow = [this]() -> const AddressIndex* { return addresses.get(); };
    host.spotOf = [this](const AddressHit& hit) { return spawnAt(hit); };
    host.startTrip = [this](const std::vector<SpawnJson>& stops, bool self, const TourPreview* tour) { startTrip(stops, self, tour); };
    host.startPreset = [this](const std::string& id) { startPreset(id); };
    host.planTour = [this](double metres, std::optional<SpawnJson> end, std::function<void(double share)> progress) { return planTour(metres, std::move(end), std::move(progress)); };
    host.tramways = [this] { return tramways(); };
    host.tourPrefs = [this] { return settings.tourPrefs; };
    host.setTourPrefs = [this](const TourPrefs& p) {
      settings.tourPrefs = p;
      saveSettings(settings);
    };
    host.roadsKnown = [this] { return routeGraphNow() != nullptr; };
    host.routeFailReason = [this] { return std::string(routeFailKey(lastRouteFail)); };
    host.tripActive = [this] { return demo != nullptr; };
    host.endTrip = [this] { endDemo("ended"); };
    host.latLon = [](double x, double z) { return worldToLatLon(x, z); };
    host.aerial = [this] { return settings.reality.aerial; };
    host.setAerial = [this](bool on) {
      settings.reality.aerial = on;
      saveSettings(settings);
    };
    host.transit = [this] { return transitData(); };
    host.watch = [this](const WatchRequest& v) { startWatch(v); };
    host.ride = [this](const LineRideRequest& r) { rideLine(r); };  // (2.6 lane c)
    host.clockTo = [this](const LineRideRequest& r) { clockToLine(r); };
    host.roads = [this, &world]() -> const RoadSource* {
      RouteGraph* g = routeGraphNow();
      if (!g) return nullptr;
      mapRoads = std::make_unique<RoadSource>(roadSource(*g, netIndex.get(), world));
      return mapRoads.get();
    };
    host.flying = [this] { return aircraft != nullptr; };
    host.teleportAir = [this](const SpawnJson& spot, double height) { flyFrom(spot, height); };
    host.close = [this] { closeMap(); };
    // 2.0: one map for all regions – which one is open, and "Open this map": the choice is kept and the game starts anew with it
    host.region = [this] { return this->app.regionId; };
    host.onOpenRegion = [this](const Region& r) {
      settings.region = r.id;
      settings.regionAsked = true;   // 2.0: chosen (also the site's own map, id "")
      saveSettings(settings);
      plat::reload();
    };
    // 2.0: "Put the car here" on another region's road: that region, and the drive begins there at once after the reload (game/startat.h)
    host.startInRegion = [this](const Region& r, const SpawnJson& spot) {
      saveStartAt(r.id, spot);
      settings.region = r.id;
      settings.regionAsked = true;   // 2.0: chosen (also the site's own map, id "")
      saveSettings(settings);
      plat::reload();
    };
    host.regionFiles = [this](const std::string& id) -> std::string {
      if (id.empty()) return this->app.baseUrl;
      return std::string(MAP_ASSETS_URL) + REGIONS_DIR + "/" + id + "/";
    };
    // 3.0.0: Offline map region export (.tar compatible with Desktop & Android MapPack)
    host.exportSource = [this]() -> RegionExportSource {
      RegionExportSource src;
      if (this->app.world) {
        const World& w = *this->app.world;
        src.meta = w.json.meta;
        src.places = w.json.places;
        src.spawns = w.json.spawns;
        src.yard = w.json.yard;
      }
      if (this->app.map) {
        src.mapNodes = this->app.map->mapNodes;
        src.mapEdges = this->app.map->mapEdges;
        src.tileGrid = (this->app.mapSource && this->app.mapSource->isSeamless()) ? this->app.mapSource->tileGrid() : this->app.map->tiles;
        src.chunkGrid = this->app.map->chunkGrid();
      }
      if (this->app.mapSource && this->app.mapSource->isSeamless()) {
        src.latLonToWorld = [this](double lat, double lon) -> std::pair<double, double> {
          return this->app.mapSource->latLonToWorld(lat, lon);
        };
      } else {
        src.latLonToWorld = [](double lat, double lon) { return latLonToWorld(lat, lon); };
      }
      src.snapCenterSpawn = [this](double x, double z) { return roadSpot(x, z, "", 500); };
      if (std::shared_ptr<RegionTiles> rt = this->app.regionTiles) {
        src.tileBytesEstimate = [rt](const std::string& key) { return rt->tileSizeBytes(key); };
      }
      const std::string base = this->app.baseUrl;
      const std::string ver = this->app.map ? this->app.map->version : std::string();
      const auto tileFetchFn = (this->app.tiles && this->app.tiles->fetch) ? this->app.tiles->fetch : std::function<Task<plat::Response>(std::string)>{};
      src.fetchTile = [base, ver, tileFetchFn](std::string key) -> Task<std::optional<Bytes>> {
        const std::string url = base + "tiles/" + key + ".fsb" + (ver.empty() ? "" : "?v=" + ver);
        plat::Response res;
        if (tileFetchFn) {
          res = co_await tileFetchFn(url);
        } else {
          plat::Request req;
          req.url = url;
          res = co_await mapFetch(std::move(req));
        }
        if (!res.ok() || res.body.empty()) co_return std::nullopt;
        co_return std::move(res.body);
      };
      if (std::shared_ptr<MapLoader> ml = this->app.map) {
        src.fetchMapFile = [ml](std::string path) -> Task<std::optional<Bytes>> { co_return co_await ml->file(std::move(path)); };
      }
      return src;
    };
    host.activateOfflinePack = [this](const std::string& packId) -> Task<bool> {
      const bool ok = co_await useMapPack(packId, this->app.baseUrl);
      if (ok || packId.empty()) {
        settings.mapPack = ok ? packId : std::string();
        this->app.mapPackId = settings.mapPack;
        saveSettings(settings);
      }
      co_return ok || packId.empty();
    };
    host.activeOfflinePackId = [this]() -> std::string {
      if (auto p = activeMapPack()) return p->info.id;
      return settings.mapPack;
    };
    // 3.0.3: Zone analyzer, multi-day transport/bike-safe planner & real-world live GPS+IMU navigator
    gpsNav = std::make_unique<RealWorldNavigator>();
    host.analyzeZone = [this](const PlanZone& zone, const ZoneFilters& filters, const TransportMode& transport) {
      return analyzeZoneRoadsForMap(zone, filters, transport);
    };
    host.zoneCoverageOverlay = [this](const PlanZone& zone, const ZoneFilters& filters, const TransportMode& transport) {
      return zoneCoverageOverlayForMap(zone, filters, transport);
    };
    host.planMultiDay = [this](MultiDayRequest req, std::function<void(double share)> progress) {
      return planMultiDayForMap(std::move(req), std::move(progress));
    };
    host.togglePlanDeadEnds = [this](const SavedPlan& basePlan, bool includeDeadEnds, const PlannerSettings& settings,
                                     std::function<void(const PlanProgressInfo&)> progress) {
      return togglePlanDeadEndsForMap(basePlan, includeDeadEnds, settings, std::move(progress));
    };
    host.planOverlapStats = [this](const SavedPlan& plan) { return planOverlapStatsForMap(plan); };
    host.recalculatePlan = [this](const SavedPlan& plan, int activeDayIndex, const SpawnJson& fromSpot,
                                  const std::vector<double>& actualTrack, std::function<void(double share)> progress) {
      return recalculatePlanForMap(plan, activeDayIndex, fromSpot, actualTrack, std::move(progress));
    };
    host.planHomeRoute = [this](HomeRouteRequest req) {
      return planHomeRouteForMap(std::move(req));
    };
    host.adaptRouteForPace = [this](PaceAdjustRequest req) {
      return adaptRouteForPaceForMap(std::move(req));
    };
    host.notePaceAdjusted = [this](double savedSec) {
      if (gpsNav) gpsNav->notePaceRouteAdjusted(savedSec);
    };
    host.setGpsPlannedDuration = [this](double plannedSec) {
      if (gpsNav && plannedSec > 0.0) gpsNav->setPlannedDuration(plannedSec);
    };
    host.pickRoadAt = [this](double wx, double wz, bool entireStreet) {
      return pickRoadAtForMap(wx, wz, entireStreet);
    };
    host.routeStreets = [this](const std::vector<int>& ways, const std::vector<double>& line) {
      return routeStreetsForMap(ways, line);
    };
    host.gpsActiveRouteLine = [this]() -> std::vector<double> {
      return gpsNav ? gpsNav->activeRouteLine() : std::vector<double>{};
    };
    host.gpsNavState = [this]() -> LiveNavState {
      return gpsNav ? gpsNav->state() : LiveNavState{};
    };
    host.gpsRecordedLine = [this]() -> std::vector<double> {
      return gpsNav ? gpsNav->recordedWorldLine() : std::vector<double>{};
    };
    host.gpsCountedLine = [this]() -> std::vector<double> {
      return gpsNav ? gpsNav->countedWorldLine() : std::vector<double>{};
    };
    host.gpsUncountedLine = [this]() -> std::vector<double> {
      return gpsNav ? gpsNav->uncountedWorldLine() : std::vector<double>{};
    };
    host.setCountUnique = [this](bool on) {
      setCountUniqueStreets(on);
    };
    host.uncountLastSeconds = [this](double seconds) -> int {
      return gpsNav ? gpsNav->uncountLastSeconds(seconds) : 0;
    };
    host.setGpsHomeBudget = [this](bool hasHome, double hx, double hz, double cruiseKmh, double budgetSec, double bufferSec) {
      if (gpsNav) {
        gpsNav->setHomeTarget(hasHome, hx, hz, cruiseKmh);
        gpsNav->setTripTimeBudget(budgetSec, bufferSec);
      }
      gpsNavCfg.tripTimeBudgetSec = std::max(0.0, budgetSec);
      gpsNavCfg.returnBufferSec = std::clamp(bufferSec, 60.0, 3600.0);
    };
    host.estimateRouteElev = [this](const std::vector<double>& line, const TransportMode& transport,
                                    double ebikeKmh, double customKmh, double battWh) -> ElevationBatteryStats {
      const FarGround* fg = (far && far->data) ? &*far->data : nullptr;
      return estimateElevationAndBattery(line, this->app.world, fg, transport, ebikeKmh, customKmh, battWh);
    };
    host.gpsConfig = [this]() -> GpsTrackerConfig { return gpsNavCfg; };
    host.setGpsConfig = [this](const GpsTrackerConfig& next) {
      gpsNavCfg = next;
      if (gpsNav) gpsNav->applyConfig(next);
    };
    host.worldFromLatLon = [this](double lat, double lon) -> std::pair<double, double> {
      if (this->app.mapSource && this->app.mapSource->isSeamless()) {
        return this->app.mapSource->latLonToWorld(lat, lon);
      }
      return latLonToWorld(lat, lon);
    };
    host.osmBikePaths = [this]() -> const OsmPathNetwork* {
      return osmBikePaths_.empty() ? nullptr : &osmBikePaths_;
    };
    host.requestOsmBikePaths = [this](double minX, double minZ, double maxX, double maxZ) {
      requestOsmBikePathsForBox(minX, minZ, maxX, maxZ);
    };
    host.startGpsNav = [this](const std::vector<double>& routeLine, const std::string& transport,
                              const std::string& title, const std::string& planId, int dayIndex) -> bool {
      if (!gpsNav) gpsNav = std::make_unique<RealWorldNavigator>();
      LiveNavCallbacks cbs;
      cbs.worldFromLatLon = [this](double lat, double lon) -> std::pair<double, double> {
        if (this->app.mapSource && this->app.mapSource->isSeamless()) {
          return this->app.mapSource->latLonToWorld(lat, lon);
        }
        return latLonToWorld(lat, lon);
      };
      cbs.onUpdate = [this](const LiveNavState&) {
        if (bigMap && bigMap->isOpen()) bigMap->refreshGpsHud();
      };
      cbs.onSpeak = [this](const std::string& turnKind, double distM) {
        if (turnKind == "return_home") {
          const int mins = std::max(1, static_cast<int>(std::lround(distM / 60.0)));
          speech.say(tr("gpsNav.returnHomeVoice", settings.lang, {{"min", mins}}), settings.lang, settings);
          return;
        }
        if (turnKind == "pace_ahead" || turnKind == "pace_behind" ||
            turnKind == "pace_unreachable" || turnKind == "pace_adjusted") {
          const int mins = std::max(1, static_cast<int>(std::lround(distM / 60.0)));
          const std::string key =
              (turnKind == "pace_ahead") ? "gpsNav.pace.voiceAhead"
              : (turnKind == "pace_behind") ? "gpsNav.pace.voiceBehind"
              : (turnKind == "pace_unreachable") ? "gpsNav.pace.voiceUnreachable"
                                                 : "gpsNav.pace.voiceAdjusted";
          speech.say(tr(key, settings.lang, {{"min", mins}}), settings.lang, settings);
          return;
        }
        std::string text = tr("gpsNav.turn." + turnKind, settings.lang);
        if (turnKind != "arrive" && distM >= 15.0) {
          text += " " + formatUnit(std::round(distM / 10.0) * 10.0, Unit::Meter, settings.lang, 0);
        }
        speech.say(text, settings.lang, settings);
      };
      cbs.onPaceAutoAdjust = [this](const LiveNavState& st) {
        if (!gpsNav || !gpsNav->active() || !st.hasFix) return;
        const PlannerSettings pcfg = loadPlannerSettings();
        PaceAdjustRequest req;
        req.from.x = st.x;
        req.from.z = st.z;
        req.from.kind = "street";
        req.transport = st.transport;
        req.filters = pcfg.filters;
        req.bikeSafety = pcfg.bikeSafety;
        req.ebikeSpeedKmh = pcfg.ebikeSpeedKmh;
        req.customSpeedKmh = pcfg.customSpeedKmh;
        req.rideProfile = pcfg.rideProfile;
        req.hillMode = pcfg.hillMode;
        req.ebikeBatteryWh = pcfg.ebikeBatteryWh;
        req.avoidAreas = pcfg.avoidAreas;
        req.avoidRoads = pcfg.avoidRoads;
        req.pace = st.paceProfile;
        req.currentRemainingEtaSec = st.etaSec;
        req.remainingBudgetSec = std::max(120.0, st.paceTargetSec - st.elapsedSec);
        req.actualTrackLine = gpsNav->countedWorldLine();

        if (!st.planId.empty()) {
          for (const SavedPlan& sp : loadSavedPlans()) {
            if (sp.id == st.planId) {
              req.activePlan = sp;
              req.activeDayIndex = std::max(0, st.dayIndex);
              req.zone = sp.zone;
              if (sp.roundTrip && !sp.start.kind.empty()) {
                req.goal = sp.start;
              } else if (req.activeDayIndex < static_cast<int>(sp.days.size()) &&
                         sp.days[static_cast<size_t>(req.activeDayIndex)].line.size() >= 2) {
                const auto& dl = sp.days[static_cast<size_t>(req.activeDayIndex)].line;
                req.goal.x = dl[dl.size() - 2];
                req.goal.z = dl.back();
                req.goal.kind = "street";
              }
              break;
            }
          }
        }
        if (req.goal.kind.empty() && pcfg.home.hasHome) {
          req.goal = pcfg.home.spot;
        }
        if (req.goal.kind.empty()) return;

        auto job = [this, req = std::move(req)]() mutable -> Task<void> {
          auto res = co_await adaptRouteForPaceForMap(std::move(req));
          if (!res || res->route.line.size() < 4 || !gpsNav || !gpsNav->active()) co_return;
          std::string pid = gpsNav->state().planId;
          int dIdx = gpsNav->state().dayIndex;
          if (res->updatedPlan) {
            saveSavedPlan(*res->updatedPlan);
            pid = res->updatedPlan->id;
          }
          gpsNav->updateActiveRoute(res->route.line, pid, dIdx);
          refreshGpsRouteProfile(res->route.line, gpsNav->state().transport, 0.0);
          gpsNav->notePaceRouteAdjusted(res->savedSec);
          if (bigMap && bigMap->isOpen()) bigMap->refreshGpsHud();
        };
        job().detach();
      };
      cbs.onAutoRecalc = [this](double wx, double wz, double) {
        if (!gpsNav || !gpsNav->active()) return;
        const LiveNavState st = gpsNav->state();
        if (st.planId.empty()) return;
        std::optional<SavedPlan> found;
        for (const SavedPlan& sp : loadSavedPlans()) {
          if (sp.id == st.planId) {
            found = sp;
            break;
          }
        }
        if (!found) return;
        SpawnJson from;
        from.x = wx;
        from.z = wz;
        from.kind = "street";
        const int dIdx = std::max(0, st.dayIndex);
        const std::vector<double> actual = gpsNav->countedWorldLine();
        auto job = [this, plan = *found, dIdx, from, actual]() -> Task<void> {
          auto updated = co_await recalculatePlanForMap(plan, dIdx, from, actual, nullptr);
          if (updated && dIdx < static_cast<int>(updated->days.size())) {
            saveSavedPlan(*updated);
            if (gpsNav && gpsNav->active()) {
              gpsNav->updateActiveRoute(updated->days[static_cast<size_t>(dIdx)].line, updated->id, dIdx);
            }
            if (bigMap && bigMap->isOpen()) bigMap->refreshGpsHud();
          }
        };
        job().detach();
      };
      gpsNavCfg.countForUnique = countUniqueStreets;
      const PlannerSettings pcfg = loadPlannerSettings();
      if (pcfg.home.hasHome) {
        gpsNav->setHomeTarget(true, pcfg.home.spot.x, pcfg.home.spot.z,
                              effectiveSpeedKmh(transport, pcfg.ebikeSpeedKmh, pcfg.customSpeedKmh));
      } else if (routeLine.size() >= 2) {
        gpsNav->setHomeTarget(true, routeLine[0], routeLine[1],
                              effectiveSpeedKmh(transport, pcfg.ebikeSpeedKmh, pcfg.customSpeedKmh));
      }
      if (pcfg.tripTimeBudgetHours > 0.05) {
        gpsNavCfg.tripTimeBudgetSec = pcfg.tripTimeBudgetHours * 3600.0;
        gpsNavCfg.returnBufferSec = pcfg.returnBufferMin * 60.0;
      }
      const bool started = gpsNav->start(gpsNavCfg, routeLine, transport, title, planId, dayIndex, std::move(cbs));
      if (started && routeLine.size() >= 4) {
        double plannedSec = 0.0;
        if (!planId.empty()) {
          for (const SavedPlan& sp : loadSavedPlans()) {
            if (sp.id == planId && dayIndex >= 0 && dayIndex < static_cast<int>(sp.days.size())) {
              plannedSec = sp.days[static_cast<size_t>(dayIndex)].estSeconds;
              break;
            }
          }
        }
        refreshGpsRouteProfile(routeLine, transport, plannedSec);
      }
      return started;
    };
    host.pauseGpsNav = [this](bool paused) {
      if (gpsNav) gpsNav->setPaused(paused);
    };
    host.stopGpsNav = [this](bool save) -> std::optional<GpsTrackRecord> {
      return gpsNav ? gpsNav->stop(save) : std::nullopt;
    };
    host.startTestNav = [this](const std::vector<double>& routeLine, const std::string& transport,
                               const std::string& title) -> bool {
      if (routeLine.size() < 4) return false;
      if (!gpsNav) gpsNav = std::make_unique<RealWorldNavigator>();
      LiveNavCallbacks cbs;
      cbs.worldFromLatLon = [this](double lat, double lon) -> std::pair<double, double> {
        if (this->app.mapSource && this->app.mapSource->isSeamless()) {
          return this->app.mapSource->latLonToWorld(lat, lon);
        }
        return latLonToWorld(lat, lon);
      };
      cbs.onUpdate = [this](const LiveNavState&) {
        if (bigMap && bigMap->isOpen()) bigMap->refreshGpsHud();
      };
      cbs.onSpeak = [this](const std::string& turnKind, double distM) {
        std::string text = tr("gpsNav.turn." + turnKind, settings.lang);
        if (turnKind != "arrive" && distM >= 15.0) {
          text += " " + formatUnit(std::round(distM / 10.0) * 10.0, Unit::Meter, settings.lang, 0);
        }
        speech.say(text, settings.lang, settings);
      };
      auto llFromWorld = [this](double wx, double wz) -> std::pair<double, double> {
        if (this->app.mapSource && this->app.mapSource->isSeamless()) {
          return this->app.mapSource->worldToLatLon(wx, wz);
        }
        return worldToLatLon(wx, wz);
      };
      const PlannerSettings pcfg = loadPlannerSettings();
      const double simKmh = effectiveSpeedKmh(transport, pcfg.ebikeSpeedKmh, pcfg.customSpeedKmh);
      GpsTrackerConfig simCfg = gpsNavCfg;
      simCfg.countForUnique = false;
      const bool ok = gpsNav->startTestSimulation(
          simCfg, routeLine, transport, title, std::move(cbs), std::move(llFromWorld), simKmh);
      if (ok) {
        refreshGpsRouteProfile(routeLine, transport, 0.0);
        if (bigMap && bigMap->isOpen()) bigMap->refreshGpsHud();
      }
      return ok;
    };
    host.retryGpsNav = [this]() {
      if (gpsNav) gpsNav->retrySensors();
    };
    host.updateGpsNavRoute = [this](const std::vector<double>& routeLine, const std::string& planId, int dayIndex) {
      if (!gpsNav) return;
      gpsNav->updateActiveRoute(routeLine, planId, dayIndex);
      if (routeLine.size() >= 4) {
        refreshGpsRouteProfile(routeLine, gpsNav->state().transport, 0.0);
      }
    };
    host.setGpsTransport = [this](const std::string& transport, double cruiseKmh) {
      if (!gpsNav) return;
      gpsNav->setTransport(transport, cruiseKmh);
      if (gpsNav->state().active && gpsNav->activeRouteLine().size() >= 4) {
        refreshGpsRouteProfile(gpsNav->activeRouteLine(), gpsNav->state().transport, 0.0);
      }
      if (bigMap && bigMap->isOpen()) bigMap->refreshGpsHud();
    };
    host.currentGpsRecord = [this]() -> std::optional<GpsTrackRecord> {
      return gpsNav ? gpsNav->currentRecordSnapshot() : std::nullopt;
    };
    host.startSavedDay = [this](const SavedPlan& plan, int dayIndex, bool self) {
      startSavedPlanDay(plan, dayIndex, self);
    };
    host.startGpsTrackIn3d = [this](const GpsTrackRecord& rec, bool self) {
      startGpsTrackIn3d(rec, self);
    };
    host.setLang = [this](const std::string& nextLang) {
      if (nextLang.empty() || nextLang == settings.lang) return;
      settings.lang = nextLang;
      saveSettings(settings);
      applyLanguage();
    };
    bigMap = std::make_unique<BigMap>(std::move(host));
  }
  // 2.0: the names of the roads that come are kept for the map's search field
  app.map->listen({.added = [this](const WorldChange& c) {
    if (bigMap) bigMap->noteStreets(c.edges);
  }, .removed = nullptr});
  // the driven path is written down now and then; make sure the last stretch is, too
  dom::window().on("pagehide", [this](dom::Event&) { path->save(); });
  hud->onSettingsChanged = [this] { applySettings(); };
  hud->onLicensePlateChanged = [this](const std::string& next) {
    settings.licensePlate = plate::sanitizeLicensePlate(next, plate::DEFAULT_LICENSE_PLATE);
    refreshPlateRoots(true);
  };
  // 2.4 (lane p): a version of a tile chosen from the corner label (game_devmap.cpp)
  hud->onTileVersion = [this](const std::string& tile, int part, const std::string& when) { onTileVersion(tile, part, when); };
  hud->onTiltSteer = [this](bool on) { return setTiltSteer(on); };
  // (issue #4 item 1: a HID joystick through WebHID – opened from the settings' gesture)
  hud->onHidConnect = [this]() -> Task<bool> { return input->openHid(); };
  // (the autopilot's stop button: the player takes over the drive it was doing)
  hud->onStopAutopilot = [this] {
    if (demo) endDemo("taken");
  };
  // (later: hud.onTileVersion – game.ts:971)
  rules->onViolation = [this](const Violation& v) {
    hud->toast(v);
    faultLog->add({.t = plat::dateMs(), .id = v.id, .severity = v.severity, .data = v.data, .street = rules->context.roadName, .mode = lesson ? lesson->id : "free", .x = jsRound(v.x), .z = jsRound(v.z)});
    // (on the timeline of the replay too)
    recorder.note({.t = time, .id = v.id, .severity = v.severity, .data = v.data});
    audio->click("chime");
    if (v.severity == "fail" && lesson && lesson->kind == "exam" && failT < 0) failT = time + 2.5;
    // --- 2.6 lane x: a lesson of a patch failed by a fault of a kind it names, or by more faults than it allows ---
    if (lesson && v.severity != "hint")
      if (const CustomLesson* pass = lessonPassOf(lesson->id)) {
        bool fail = std::find(pass->fails.begin(), pass->fails.end(), v.id) != pass->fails.end();
        if (pass->most >= 0) {
          int faults = 0;
          for (const Violation& w : rules->log) faults += w.severity != "hint" ? 1 : 0;
          fail = fail || faults > pass->most;
        }
        if (fail) {
          if (!rules->log.empty() && rules->log.back().severity != "fail") rules->log.back().severity = "fail";
          if (failT < 0) failT = time + 2.5;
        }
      }
    // --- 2.6 lane x: end ---
  };
  hud->attachInput(*input);
  // test overrides (not saved): ?quality=low|medium|high&mirrors=off|alternate|full&traffic=0..1
  const std::optional<std::string> qq = q.get("quality");
  if (qq && (*qq == "verylow" || *qq == "low" || *qq == "medium" || *qq == "high" || *qq == "ultra" || *qq == "nomercy")) {
    settings.quality = *qq;
    settings.graphics = *GRAPHICS_PRESETS.find(*qq);
    if (*qq == "low") settings.render3d = 0.7;
    // (2.2.3: "very low" with its resolutions)
    if (*qq == "verylow") {
      settings.render3d = VERY_LOW.render3d;
      settings.pixelCap = VERY_LOW.pixelCap;
      settings.mirrors = VERY_LOW.mirrors;
    }
  }
  const std::optional<std::string> qgi = q.get("gi");
  if (qgi) {
    if (*qgi == "0" || *qgi == "off" || *qgi == "false") {
      settings.peLighting = false;
      settings.peLightingSet = true;
    } else if (*qgi == "1" || *qgi == "on" || *qgi == "true" || *qgi == "high" || *qgi == "ultra") {
      settings.peLighting = true;
      settings.peLightingSet = true;
    }
  }
  const std::optional<std::string> qm = q.get("mirrors");
  if (qm && (*qm == "off" || *qm == "alternate" || *qm == "full")) settings.mirrors = *qm;
  // (a number that is none – ?traffic=x – is left out: cast to a whole number later, NaN would be undefined)
  if (q.get("traffic") && !q.get("traffic")->empty() && std::isfinite(jsNumber(*q.get("traffic")))) settings.traffic = jsNumber(*q.get("traffic"));
  // ?vehicle=truck|car chooses the vehicle for this visit
  const std::optional<std::string> qv = q.get("vehicle");
  const std::optional<VehicleKind> kind = vehicleKind(qv.value_or(""));
  // (a kind whose vehicle is not in this build – game/vehicles.h – is not chosen)
  if (kind && VEHICLES.find(*kind)) settings.vehicle = *kind;
  // ?onfoot=1: this visit's drives begin beside the vehicle (the setting itself is not changed)
  if (q.get("onfoot") == "1") settings.startOutside = true;
  applySettings();
  // (the tilt steering saved on: the listener is started here, so a phone held to steer does
  //  so without the switch being touched again – iOS asks its permission at the first touch,
  //  which ui/tiltsteer.ts waits for; a device that reports nothing leaves the setting off)
  if (settings.tiltSteer) setTiltSteer(true).detach();

  // developer / test shortcuts: ?start=<mode>&spawn=<n>&view=chase&auto=<throttle>&cam=x,y,z,yaw,pitch&look=yaw,pitch
  const std::optional<std::string> view = q.get("view");
  cameraMode = view && (*view == "chase" || *view == "cockpit" || *view == "free") ? *view : settings.view;
  input->resetLook(cameraMode == "chase", cameraMode == "free");
  const std::optional<std::string> cam = q.get("cam");
  if (cam && !cam->empty()) {
    const std::vector<double> c = numbersOf(*cam);
    cameraMode = "dev";
    free.pos.set(at(c, 0, JS_NAN), at(c, 1, JS_NAN), at(c, 2, JS_NAN));
    free.yaw = (at(c, 3, 0) * M_PI) / 180;
    free.pitch = (at(c, 4, -15) * M_PI) / 180;
    free.useQuaternion = false;
    free.hasFocus = false;
  }
  autoDrive = numberOf(q.get("auto"));
  // 2.4 (lane r): ?reality=1|test opens the reality view once the drive has started ("test": with a drawn panorama),
  // ?rv=panoramax,kartaview switches services on for this visit
  autoReality = q.get("reality").value_or("");
  for (const std::string& s : split(q.get("rv").value_or(""), ",")) {
    if (s == "panoramax") settings.reality.panoramax = true;
    else if (s == "kartaview") settings.reality.kartaview = true;
    else if (s == "mapillary") settings.reality.mapillary = true;
  }
  // ?notice=red|yellow|both shows sample notices, ?touch=on|off forces the on-screen controls,
  // ?addr=<street and number> starts at that address
  autoNotice = q.get("notice").value_or("");
  // ?map=1|aerial opens the full-screen map once the drive has started ("aerial": close up, with aerial photographs)
  autoMap = q.get("map").value_or("");
  // (later: ?tram=1 – game.ts:1024)
  // ?demo=x,z;x,z starts a demonstration drive to these places of the map once the drive has started,
  // ?tour=<km> one along a tour of the streets of that length; with &self=1 the player drives and is shown the way
  autoDemo.clear();
  for (const std::string& p : split(q.get("demo").value_or(""), ";"))
    if (p.find(',') != std::string::npos) autoDemo.push_back(numbersOf(p));
  {
    const double t = numberOf(q.get("tour"));
    autoTour = std::isnan(t) ? 0 : t;
  }
  autoSelf = q.get("self") == std::optional<std::string>("1");
  const std::optional<std::string> tc = q.get("touch");
  if (tc && (*tc == "on" || *tc == "off" || *tc == "auto")) settings.touchControls = *tc;
  const std::optional<std::string> look = q.get("look");
  if (look && !look->empty()) {
    const std::vector<double> l = numbersOf(*look);
    input->c.lookYaw = (at(l, 0, 0) * M_PI) / 180;
    debugLook = std::array<double, 2>{(at(l, 0, 0) * M_PI) / 180, (at(l, 1, 0) * M_PI) / 180};
  }
  // 2.0: a place chosen on another region's roads before the reload (game/startat.h): the drive begins there, without the menu
  const std::optional<SpawnJson> startAt = takeStartAt(app.regionId);
  const std::optional<std::string> atPlace = q.get("at");
  if (atPlace && !atPlace->empty()) {
    const std::vector<double> p = numbersOf(*atPlace);
    SpawnJson test;
    test.name = "Test";
    test.x = at(p, 0, JS_NAN);
    test.z = at(p, 1, JS_NAN);
    test.yaw = (at(p, 2, 0) * M_PI) / 180;
    test.kind = "street";
    world.json.spawns.insert(world.json.spawns.begin(), test);
  }
  // 2.0: the place chosen on another region: an address of the drive (as 1.7.7's places chosen on the menu's map,
  // ui/stage.ts startFromSpot) – the spawns keep their numbers.  "Put the car here" is a road vehicle's: the aeroplane
  // or a crane chosen before goes back to the car.
  std::optional<AddressHit> startHit;
  if (startAt) {
    if (const VehicleDef* d = VEHICLES.find(settings.vehicle); !d || d->model == "plane" || d->crane) {
      settings.vehicle = "car";
      saveSettings(settings);
    }
    AddressHit hit;
    hit.label = startAt->name.empty() ? tr("mapPlace", settings.lang) : startAt->name;
    hit.street = startAt->name;
    hit.x = startAt->x;
    hit.z = startAt->z;
    hit.exact = false;
    startHit = hit;
  }
  last = plat::nowMs();
  looping = true;
  if (!app.regionLoadError.empty()) {
    tipText = app.regionLoadError;
    tipUntil = time + 12;
    if (hud) hud->message("Map region failed to load", app.regionLoadError);
    // Also attach a visible dismissible banner directly to the UI root so the warning is seen on the main menu (where the HUD is hidden).
    dom::El banner = dom::el("div", "region-load-error");
    banner.style("position", "fixed");
    banner.style("top", "12px");
    banner.style("left", "50%");
    banner.style("transform", "translateX(-50%)");
    banner.style("zIndex", "99");
    banner.style("maxWidth", "min(92vw, 560px)");
    banner.style("padding", "10px 14px");
    banner.style("borderRadius", "10px");
    banner.style("background", "rgba(130, 24, 24, 0.94)");
    banner.style("color", "#fff");
    banner.style("font", "600 13px/1.35 system-ui, sans-serif");
    banner.style("boxShadow", "0 4px 16px rgba(0,0,0,0.45)");
    banner.style("display", "flex");
    banner.style("alignItems", "center");
    banner.style("gap", "10px");
    banner.append(dom::el("span", "", "Map region failed to load: " + app.regionLoadError));
    dom::El close = dom::el("button", "", "×");
    close.type("button");
    close.style("background", "transparent");
    close.style("border", "0");
    close.style("color", "#fff");
    close.style("fontSize", "18px");
    close.style("cursor", "pointer");
    close.style("padding", "0 4px");
    close.onclick([banner]() mutable { banner.remove(); });
    banner.append(close);
    ui.append(banner);
  }
  plat::requestAnimationFrame([this](double t) { frame(t); });
  const std::optional<std::string> start = q.get("start");
  const std::optional<std::string> addr = q.get("addr");
  const double spawnAsked = numberOf(q.get("spawn"));
  const int spawnIdx = std::isfinite(spawnAsked) ? static_cast<int>(std::max(-1e6, std::min(1e6, spawnAsked))) : 0;
  if (start && !start->empty() && addr && !addr->empty()) {
    [](Game* self, std::string start, std::string addr, int spawnIdx) -> Task<void> {
      AddressIndex* ix = co_await self->loadAddresses();
      const std::vector<SpawnJson>& spawns = self->app.world->json.spawns;
      std::optional<AddressIndex::Near> near;
      if (spawnIdx >= 0 && spawnIdx < static_cast<int>(spawns.size())) near = AddressIndex::Near{spawns[spawnIdx].x, spawns[spawnIdx].z};
      const std::vector<AddressHit> hits = ix ? ix->search(addr, 1, near) : std::vector<AddressHit>();
      self->begin(start, spawnIdx, true, hits.empty() ? nullptr : &hits[0]);
    }(this, *start, *addr, spawnIdx).detach();
  } else if (startHit) begin("free", settings.lastStart.spawn, true, &*startHit);   // 2.0
  else if (start && !start->empty()) begin(*start, spawnIdx, true);
  else if (!newMapOfRegion(app.regionId).empty() && takeEditAfterLoad()) {
    // 2.5 (lane nm – G2): a map just made ("New map" of the menu): a free drive at its start, and the editor opened there
    afterPlace = [this] {
      // (where the editor can be: not on SDL yet – G5)
      if (!canEdit()) return;
      vehicle->getModelPosition(mpos.data());
      enterEditor(mpos[0], mpos[1], mpos[2]);
    };
    begin("free", 0, true);
  } else {
    toMenu();
    startWhereIAm();
  }
}

/**
 * Developer: look from (x, height above the ground, z) towards the compass heading (degrees, 0 north, clockwise
 * as photos are) and pitch (degrees, up positive) with a vertical field of view – the world loads round it.
 */
double Game::devView(double x, double h, double z, double heading, double pitch, double fov, bool absolute) {
  cameraMode = "dev";
  // (the player's vehicle out of the picture – its parts, not its root: the loop draws while the root is shown)
  for (const ObjectPtr& c : model().root->children) c->visible = false;
  const double g = app.tiles->heightAt(x, z);
  free.pos.set(x, absolute ? h : (std::isnan(g) ? 200 : g) + h, z);
  free.yaw = (-heading * M_PI) / 180;
  free.pitch = (pitch * M_PI) / 180;
  free.useQuaternion = false;
  free.hasFocus = false;
  devFov = fov;
  return std::isnan(g) ? JS_NAN : g;
}

void Game::onTile(LoadedTile& tile, bool loaded) {
  if (services) services->tile(tile, loaded);
  // (where a car may be put down: the loaded area, the footprints of its buildings – game/spawncar.ts)
  {
    const SectionArray* pts = tile.data.get("collPts");
    const SectionArray* cnt = tile.data.get("collCnt");
    std::vector<float> ringHeights;
    if (loaded && pts && cnt && !cnt->u16.empty()) {
      const SectionArray* bpos = tile.data.get("bldg_pos");
      if (bpos && bpos->size() >= 9) {
        // Compute approximate roof-to-base height per 12 m cell from baked building vertices for 2.5D map extrusion.
        constexpr double CELL = 12.0;
        std::unordered_map<int64_t, std::pair<float, float>> span;
        span.reserve(256);
        const auto cellKey = [](int gx, int gz) -> int64_t {
          return (static_cast<int64_t>(gx) << 32) ^ static_cast<uint32_t>(gz);
        };
        const size_t nVerts = bpos->size() / 3;
        const size_t stride = nVerts > 6000 ? 3 : 1;
        for (size_t v = 0; v < nVerts; v += stride) {
          const double wx = tile.header.cx + bpos->at(v * 3) * POS_XZ_SCALE;
          const double wy = tile.header.yBase + bpos->at(v * 3 + 1) * POS_Y_SCALE;
          const double wz = tile.header.cz + bpos->at(v * 3 + 2) * POS_XZ_SCALE;
          const int gx = static_cast<int>(std::floor(wx / CELL));
          const int gz = static_cast<int>(std::floor(wz / CELL));
          const int64_t k = cellKey(gx, gz);
          auto it = span.find(k);
          if (it == span.end()) {
            span.emplace(k, std::pair<float, float>{static_cast<float>(wy), static_cast<float>(wy)});
          } else {
            if (static_cast<float>(wy) < it->second.first) it->second.first = static_cast<float>(wy);
            if (static_cast<float>(wy) > it->second.second) it->second.second = static_cast<float>(wy);
          }
        }
        ringHeights.resize(cnt->u16.size(), 0.0f);
        size_t off = 0;
        for (size_t r = 0; r < cnt->u16.size(); ++r) {
          const size_t n = cnt->u16[r];
          if (n >= 3 && off + n * 2 <= pts->f32.size()) {
            double cxR = 0.0;
            double czR = 0.0;
            for (size_t i = 0; i < n; ++i) {
              cxR += pts->f32[off + i * 2];
              czR += pts->f32[off + i * 2 + 1];
            }
            cxR /= static_cast<double>(n);
            czR /= static_cast<double>(n);
            const int gx = static_cast<int>(std::floor(cxR / CELL));
            const int gz = static_cast<int>(std::floor(czR / CELL));
            float bestH = 0.0f;
            for (int dz = -1; dz <= 1; ++dz) {
              for (int dx = -1; dx <= 1; ++dx) {
                auto it = span.find(cellKey(gx + dx, gz + dz));
                if (it != span.end()) {
                  const float h = it->second.second - it->second.first;
                  if (h > bestH) bestH = h;
                }
              }
            }
            if (bestH >= 2.2f) ringHeights[r] = std::clamp(bestH, 3.0f, 48.0f);
          }
          off += n * 2;
        }
      }
    }
    spawnCars->tile(tile.key, TileBox{tile.header.cx, tile.header.cz, tile.header.size}, pts ? &pts->f32 : nullptr,
                    cnt ? &cnt->u16 : nullptr, loaded, ringHeights.empty() ? nullptr : &ringHeights);
  }
  if (loaded) {
    // What stands in a lane (a fault of the map) is taken out of the way: sign posts are moved
    // beside the lane, lamps dropped, walls lose the pieces that reach in.  Maps built since do
    // this themselves and mark their tiles.
    // the signs the map was built without (signs.json.gz), on the ground where they stand
    // (2.2, lane B: they are in the list already – put there before the world editor's patches were applied to it,
    // PatchSet::gameSigns below – and are stood on the ground here, now that there is one)
    ExtraSigns::stand(tile.header.signs, [this](double x, double z, double y) { return footGround(x, z, y); });
    const bool clear = !(tile.header.clr && *tile.header.clr);
    if (clear) {
      clearSigns(*lanes, tile.header.signs);
      clearObjects(*lanes, tile.header.objects);
    }
    signsBesideRoad(tile.header.signs);
    props->add(tile);
    grass->add(tile);
    signs->add(tile);
    std::vector<double> discs;
    // (2.3, editor lane F – B3: what a patch says of the tile's collisions – things without, editor/tools/collision.h)
    const patch::TileCollision* coll = app.patches ? app.patches->collision(tile.key) : nullptr;
    if (destructibles) destructibles->removeTile(tile.key);
    for (const SignPost& s : tile.header.signs) {
      if (!(coll && coll->signs.count(s.ed))) {
        discs.insert(discs.end(), {s.x, s.y, s.z, 0.06});
        if (destructibles) {
          destructibles->addSign(tile.key, s.x, s.y, s.z, s.yaw, s.s.empty() ? std::string_view{} : std::string_view(s.s[0]));
        }
      }
    }
    // (2.2, lane B: what the world editor can place beside the lamps – a mirror, a bollard, a bench, a bin – stands in the way too)
    for (const TileObject& o : tile.header.objects) {
      if (const double post = propPost(o.k); post > 0 && !(coll && coll->objects.count(o.ed))) {
        discs.insert(discs.end(), {o.x, o.y, o.z, post});
        if (destructibles && !patch::hasModel(o)) {
          if (o.k == "lamp") {
            const bool skipLamp = (props && props->lampSkip && props->lampSkip(o.x, o.z)) ||
                                  (props && props->treeSkip && props->treeSkip(o.x, o.z));
            if (!skipLamp) destructibles->addLamp(tile.key, o.x, objectY(o), o.z, o.yaw.value_or(0.0));
          } else if (o.k == "bollard") {
            destructibles->addBollard(tile.key, o.x, objectY(o), o.z);
          } else if (o.k == "mirror") {
            destructibles->addMirrorPost(tile.key, o.x, objectY(o), o.z, o.yaw.value_or(0.0));
          }
        }
      }
    }
    const auto f32 = [&](const char* name) -> const std::vector<float>* {
      const SectionArray* a = tile.data.get(name);
      return a ? &a->f32 : nullptr;
    };
    const auto u16 = [&](const char* name) -> const std::vector<uint16_t>* {
      const SectionArray* a = tile.data.get(name);
      return a ? &a->u16 : nullptr;
    };
    const auto u8 = [&](const char* name) -> const std::vector<uint8_t>* {
      const SectionArray* a = tile.data.get(name);
      return a ? &a->u8 : nullptr;
    };
    const std::vector<float>* trees = f32("trees");
    if (trees) {
      // only real trunks, and only where a car can plausibly get to
      for (size_t i = 0; i + 4 < trees->size(); i += 5) {
        const float kind = (*trees)[i + 4];
        if (kind == 2) continue;
        if (coll && i / 5 < tile.data.treeIds.size() && coll->trees.count(tile.data.treeIds[i / 5])) continue;  // (lane F, B3)
        if (clear && postInLane(*lanes, (*trees)[i], (*trees)[i + 1], (*trees)[i + 2])) continue;
        discs.insert(discs.end(), {(*trees)[i], (*trees)[i + 1], (*trees)[i + 2], kind == 3 ? 0.12 : 0.22});
        if (destructibles && !(props && props->treeSkip && props->treeSkip((*trees)[i], (*trees)[i + 2]))) {
          destructibles->addTree(tile.key, (*trees)[i], (*trees)[i + 1], (*trees)[i + 2],
                                 kind == 3 ? 0.24 : 0.38, static_cast<double>((*trees)[i + 3]));
        }
      }
    }
    const std::vector<float>* rings = f32("collPts");
    const std::vector<uint16_t>* ringCounts = u16("collCnt");
    const std::vector<float>* segments = f32("collSeg");
    // (2.2, lane B: the parked cars are not those of the tile's file any more – a patch took one away or put one there:
    // the walls of their outlines follow)
    std::vector<float> carWalls;
    if (coll && !coll->cars.empty() && tile.base) {
      // (2.3, lane F – B3: a car without collision is one whose walls went)
      const std::vector<ParkedCar>& now = tile.data.parkedCars();
      std::vector<ParkedCar> kept;
      std::vector<int32_t> ids;
      for (size_t i = 0; i < now.size(); i++) {
        const int32_t id = i < tile.data.carIds.size() ? tile.data.carIds[i] : static_cast<int32_t>(i);
        if (coll->cars.count(id)) continue;
        kept.push_back(now[i]);
        ids.push_back(id);
      }
      if (patchCarWalls(segments, tile.base->cars, kept, ids, carWalls)) segments = &carWalls;
    } else if (tile.base && patchCarWalls(segments, tile.base->cars, tile.data.parkedCars(), tile.data.carIds, carWalls)) segments = &carWalls;
    // --- 2.3, lane F – B3: the tile's walls a patch switched off; the patches' boxes and posts; what the traffic goes round ---
    std::vector<float> keptWalls;
    if (app.patches) {
      ed::reportCollision(*app.patches, tile);
      if (segments && ed::wallsWithCollision(*app.patches, tile, *segments, keptWalls)) segments = &keptWalls;
    }
    // --- 2.6 lane n --- (a median's hedge of a road made anew: the tile's own wall of it goes with its picture – what
    // stands there now has its walls from RoadRegen, editor/tools/roadregen.h)
    std::vector<float> hedgeless;
    if (segments && editor && editor->roadRegen()) {
      const ed::RoadRegen& made = *editor->roadRegen();
      for (size_t i = 0; i + 4 < segments->size(); i += 5) {
        const float* w = segments->data() + i;
        if (made.hedgeMasked((w[0] + w[2]) / 2.0, w[4] + 0.4, (w[1] + w[3]) / 2.0)) continue;
        hedgeless.insert(hedgeless.end(), w, w + 5);
      }
      if (hedgeless.size() != segments->size()) segments = &hedgeless;
    }
    // --- lane n: end ---
    // (put in after the walls that reach into a lane are cut back: a barrier across a lane is meant to be there)
    std::vector<float> shapeWalls;
    // --- 2.6 lane s --- (the shapes have their heights: what does not reach into one goes past – sim/collision.h tallWalls)
    std::vector<double> tallWalls, tallPosts;
    if (coll) ed::shapeTall(*coll, tallWalls, tallPosts);
    // --- 2.6 lane s: end ---
    // --- 2.3, editor B4: a thing drawn with an imported model stands in its model's box (patch/assets.h) ---
    // (2.6, lane t: kept beyond this block – the traffic and the people go round a model as round a patch's box, below)
    patch::TileCollision models;
    {
      for (const TileObject& o : tile.header.objects) {
        patch::CollShape box;
        if (openableThing(o) || patch::isPlacedPed(o)) continue;  // (2.6 lane g / 2.8.0)
        if (!(coll && coll->objects.count(o.ed)) && patch::modelShape(o, box)) models.shapes.push_back(box);
      }
      if (!models.shapes.empty()) ed::shapeTall(models, tallWalls, tallPosts);  // (2.6 lane s: with the model's height)
    }
    // --- end B4 ---
    if (roadEvents) {
      // (all of them: a tile may come before the roads under it – the cars and people only mind what is in their way)
      std::vector<PlayerState> blocks = coll ? ed::shapeBlocks(*coll) : std::vector<PlayerState>();
      // --- 2.6 lane t --- (a thing drawn with an imported model is in their way as its box is in the player's)
      for (PlayerState& b : ed::shapeBlocks(models)) blocks.push_back(std::move(b));
      // --- lane t: end ---
      if (blocks.empty()) roadEvents->placed.erase(tile.key);
      else roadEvents->placed[tile.key] = std::move(blocks);
    }
    // --- end lane F ---
    // --- 2.2, lane B: the buildings and the road paint a patch takes away are out of the tile's picture; a building
    // deleted for good is out of the collisions too (game/editor_baked.h) ---
    editorBakedTile(*this, tile);
    railEditTile(*this, tile.key);  // (2.4, lane t: the tracks patches made or took away – game/railedit.h)
    if (landmarks && app.tiles) landmarks->onTile(*app.tiles, tile.key, true);
    if (transit) transit->onTile(tile.header.cx, tile.header.cz, tile.header.size);
    const std::vector<uint8_t>* ringSkip = u8("collSkip");
    std::vector<float> keptRings;
    std::vector<uint16_t> keptCounts;
    std::vector<uint8_t> keptSkip;
    if (editorBakedRings(*this, tile, keptRings, keptCounts, keptSkip)) {
      rings = &keptRings;
      ringCounts = &keptCounts;
      ringSkip = &keptSkip;
    }
    // --- end lane B ---
    if (clear) {
      std::vector<float> walls = clearWalls(*lanes, rings, ringCounts, segments);
      walls.insert(walls.end(), shapeWalls.begin(), shapeWalls.end());  // (lane F, B3)
      collider->add({.key = tile.key, .rings = nullptr, .ringCounts = nullptr, .ringSkip = nullptr, .segments = &walls, .discs = discs, .tallWalls = tallWalls, .tallPosts = tallPosts});
    } else {
      // (lane F, B3)
      if (!shapeWalls.empty()) {
        if (segments != &keptWalls) keptWalls = segments ? *segments : std::vector<float>();
        keptWalls.insert(keptWalls.end(), shapeWalls.begin(), shapeWalls.end());
        segments = &keptWalls;
      }
      collider->add({.key = tile.key, .rings = rings, .ringCounts = ringCounts, .ringSkip = ringSkip, .segments = segments, .discs = discs, .tallWalls = tallWalls, .tallPosts = tallPosts});
    }
    openablesTile(*this, tile, true);  // (2.6 lane g: its garages drawn, its doors in the collisions)
    placedPedsTile(*this, tile, true);  // (2.8.0: placed pedestrians)
    placedVehsTile(*this, tile, true);  // (3.0.0: placed vehicles with openable doors & cargo)
    syncLandmarkColliders();
  } else {
    openablesTile(*this, tile, false);  // (2.6 lane g)
    placedPedsTile(*this, tile, false);  // (2.8.0)
    placedVehsTile(*this, tile, false);  // (3.0.0)
    if (landmarks && app.tiles) landmarks->onTile(*app.tiles, tile.key, false);
    props->remove(tile);
    grass->remove(tile.key);
    signs->remove(tile);
    collider->remove(tile.key);
    if (destructibles) destructibles->removeTile(tile.key);
    syncLandmarkColliders();
    if (roadEvents) roadEvents->placed.erase(tile.key);  // (2.3, lane F – B3)
  }
}

void Game::syncLandmarkColliders() {
  if (!landmarks || !collider) return;
  const uint64_t rev = landmarks->collisionRevision();
  if (rev == landmarkCollisionRev) return;
  // Interactive driving: installing landmarks bumps the collision revision every frame;
  // rebuild the landmark collision source at most every ~150 ms so the per-frame full
  // remove+add of all landmark wall primitives never stalls the main thread.
  if (looping) {
    const double nowMs = plat::nowMs();
    if (nowMs - lastLandmarkColliderSyncMs < 150.0) return;
    lastLandmarkColliderSyncMs = nowMs;
  }
  landmarkCollisionRev = rev;
  collider->remove("landmarks");
  LandmarkRenderer::CollisionPrims prims;
  landmarks->collectCollisions(prims);
  if (!prims.tallWalls.empty() || !prims.tallPosts.empty() || !prims.segments.empty()) {
    collider->add({.key = "landmarks",
                   .rings = nullptr,
                   .ringCounts = nullptr,
                   .ringSkip = nullptr,
                   .segments = prims.segments.empty() ? nullptr : &prims.segments,
                   .discs = {},
                   .tallWalls = prims.tallWalls,
                   .tallPosts = prims.tallPosts});
  }
}

/** Language of the page: for the browser (hyphenation, fonts, screen readers) and the writing direction. */
void Game::applyLanguage() {
  const std::string& lang = settings.lang;
  // the full tag (zh-CN, ja-JP …) also tells the browser which glyphs to take for Han characters
  dom::root().lang(localeOf(lang));
  ui.dir(isRtl(lang) ? "rtl" : "ltr");
  // (game.ts: tr('pageTitle') – the same text under the game's name of today, name.pageTitle)
  dom::document().title(tr("name.pageTitle", lang, {{"name", gameName(lang)}}));
}

void Game::applySettings() {
  Settings& s = settings;
  App& app = this->app;
  applyLanguage();
  perfLog().setConfig(VERSION, s.quality, s.pause3dInMenus, s.reality.aerial, sdlGpuUnderlaySupported);
  perfLog().setEnabled(s.perfLog);
  // 2.7.0 / 3.0.0: synchronize detailed 3D models & Poly Haven tier (default ON for High/Ultra/No Mercy; never on Low/Very Low/Primitive)
  const bool expOn = effectiveExperimentalModels(s);
  const PolyHavenTier phTier = effectivePolyHavenTier(s);
  const bool prim = primitiveGraphics(s.quality);
  expvehicle::setEnabled(expOn);
  VehicleStream::setLodBias(phTier == PolyHavenTier::Simplified ? 1 : 0);
  // The graphics: what the preset (or the advanced settings) chose – and, apart from it, the
  // resolutions: how sharp on a sharp screen, which share of it the 3D picture takes, how big the interface is.
  const Graphics& gx = s.graphics;
  app.pixelRatioCap = s.pixelCap;
  app.renderScale = s.render3d;
  // 3.0.0: High preset (Simplified Poly Haven) uses crisp 2048x2048@100m shadows (2.25x faster than 3072x3072); Ultra/No Mercy keep full 3072x3072@120m
  const int shRes = gx.shadows == "off" ? 0 : (gx.shadows == "near" ? 1536 : (phTier == PolyHavenTier::Simplified ? 2048 : 3072));
  const double shRadius = gx.shadows == "far" ? (phTier == PolyHavenTier::Simplified ? 100.0 : 120.0) : 55.0;
  app.setShadows(shRes, shRadius);
  // 3.1.0: Progressive Engine 0.2.0 real-time GI lighting (optional on High / Ultra / No Mercy; off on Medium and below)
  const PeLightingTier giTier = effectivePeLightingTier(s);
  app.renderer.lighting.tier = giTier == PeLightingTier::Ultra  ? LightingTier::Ultra
                               : giTier == PeLightingTier::High ? LightingTier::High
                                                                : LightingTier::Classic;
  if (giTier == PeLightingTier::Ultra) {
    app.renderer.lighting.giStrength = 1.05f;
    app.renderer.lighting.aoStrength = 1.05f;
    app.renderer.lighting.contactShadows = 0.90f;
    app.renderer.lighting.bloomStrength = 0.30f;
    app.renderer.lighting.shadowSoftness = 1.15f;
  } else if (giTier == PeLightingTier::High) {
    app.renderer.lighting.giStrength = 0.92f;
    app.renderer.lighting.aoStrength = 0.88f;
    app.renderer.lighting.contactShadows = 0.72f;
    app.renderer.lighting.bloomStrength = 0.22f;
    app.renderer.lighting.shadowSoftness = 1.0f;
  }
  app.tiles->viewRadius = gx.viewDistance;
  app.tiles->setPrimitive(prim);
  app.tiles->setFacades(!prim && (gx.facades || phTier != PolyHavenTier::None));
  // the ground beyond the tiles, as far as asked: then the haze lies over the far hills, not over the near streets
  const double farView = gx.farView;
  far->group->visible = farView > 0;
  far->radius = farView;
  far->inner = std::max(300.0, app.tiles->viewRadius - 200);
  app.sky.fog->near = app.tiles->viewRadius * (farView > 0 ? 0.6 : 0.3);
  app.sky.fog->far = farView > 0 ? std::max(app.tiles->viewRadius * 1.6, farView * 0.95) : app.tiles->viewRadius * 1.05;
  app.camera->far = std::max(4500.0, farView * 1.1);
  app.camera->updateProjectionMatrix();
  props->density = prim ? 0.0 : gx.propDensity;
  props->primitive = prim;
  props->setShadows(gx.propShadows);
  props->setTreeTransparency(s.transparentTrees);
  props->setTreeHeightScale(s.treeHeightScale);
  if (state == "menu") {
    plat::setScreenOrientation(s.menuAutoRotate ? "auto" : "landscape");
  }
  if (transit) transit->setPrimitive(prim);
  if (actors) actors->primitive = prim;
  // (vertical grass on the ground: the "No mercy" graphics only – many blades, only that pays for them)
  grass->setEnabled(gx.weatherFx);
  grass->density = gx.propDensity;
  // as many raindrops and snowflakes as the graphics allow
  if (outdoors) outdoors->view.quality(WEATHER_PARTICLES(s.quality == "custom" ? "medium" : s.quality));
  if (outdoors) outdoors->water.enabled(gx.water);
  // the weather on the vehicle and the roads ("No mercy"): water on the roads (the windscreen: in the frame)
  if (outdoors) outdoors->view.roadWater = gx.weatherFx;
  if (services) services->dirtShown = gx.weatherFx;
  railActors->detail(!lowGraphics(s.quality));
  ui.style("zoom", jsStr(s.uiScale));
  app.resize();
  for (const std::unique_ptr<Mirror>& m : car.mirrors) m->setEnabled(s.mirrors != "off");
  if (Mirror* im = car.instructorMirror()) im->setEnabled(s.mirrors != "off");
  // the player's vehicles in finer detail ("very high": render/cardetail.ts, render/fleetdetail.ts) or primitive box
  car.setDetail(gx.vehicleDetail);
  car.setPrimitive(prim);
  car.setCabinOpacity(s.cabinOpacity);
  for (const auto& [key, model] : models) {
    if (model == &car) continue;
    for (const std::unique_ptr<Mirror>& m : model->mirrors) m->setEnabled(s.mirrors != "off");
    if (Mirror* im = model->instructorMirror()) im->setEnabled(s.mirrors != "off");
    model->setCabinOpacity(s.cabinOpacity);
    model->setDetail(gx.vehicleDetail);
    model->setPrimitive(prim);
  }
  // (the aeroplane's model is kept beside the others: planeAdapter)
  if (planeModel) planeModel->setCabinOpacity(s.cabinOpacity);
  audio->setVolume(s.volume);
  // the music: off, now and then, or more often (made as it plays: audio/music.ts)
  audio->setMusic(s.music, s.musicVolume);
  // (2.2, editor lane C: times what the area the player is in says of traffic and people – game_editor.cpp)
  // (2.2.3: "very low" – half the traffic and people the setting asks for: VERY_LOW.traffic)
  const double fewer = s.quality == "primitive" ? PRIMITIVE_RES.traffic : s.quality == "verylow" ? VERY_LOW.traffic : 1;
  if (traffic) traffic->targetCount = static_cast<int>(jsRound(s.traffic * fewer * 34 * areaTraffic));
  // the people on foot: with the traffic, as many as the graphics allow
  if (traffic) traffic->crowd->target = crowdTarget(s.traffic * fewer * areaPeople, s.quality);
  // trams and trains come with the traffic: none when it is switched off
  if (rail) {
    rail->target = s.traffic > 0.02 ? 4 : 0;
    rail->ringMax = std::min(620.0, app.tiles->viewRadius * 0.8);
    rail->far = std::min(900.0, app.tiles->viewRadius * 1.1);
  }
  applyDevMap();  // 2.4 (lane p): the developer mode's map parts (game_devmap.cpp)
  // Unified "Keep in memory" budget: landmarks/templates, regional/macro tile caches and PartCache
  // all derive from settings.devMapRam (MiB) with sane clamps so low-RAM devices stay bounded.
  {
    const double keepMb = std::clamp(s.devMapRam, 64.0, 2048.0);
    const size_t keepBytes = static_cast<size_t>(keepMb) * 1024ull * 1024ull;
    // Dense 1:1 city zones (e.g. Baunatal roundabouts + streetscapes + trees) easily exceed 256 MiB;
    // enforce a 640 MiB desktop floor so custom roundabout/building GLBs are never skipped or thrashed.
    const size_t lmFloor = lowDevice() ? (256ull * 1024ull * 1024ull) : (640ull * 1024ull * 1024ull);
    if (landmarks) landmarks->setMaxMemoryBytes(std::max(keepBytes, lmFloor));
    if (app.regionTiles) app.regionTiles->maxCacheBytes = std::max<size_t>(32ull * 1024ull * 1024ull, keepBytes / 2u);
    if (app.mapSource && app.mapSource->macroWorld()) {
      app.mapSource->macroWorld()->maxCacheBytes = std::max<size_t>(32ull * 1024ull * 1024ull, keepBytes / 2u);
      app.mapSource->macroWorld()->pruneCache();
    }
  }
  // (issue #4 item 3: the full-screen button beside the ⋯ button follows its setting at once)
  hud->refreshFsButton();
  if (input) {
    const bool uiOpen = state != "drive" || (hud && (hud->menuOpen() || hud->layout.arranging())) || plateEditorOpen() ||
                        (healthPanel && healthPanel->isOpen()) || (bigMap && bigMap->isOpen());
    input->setFreeMouseLook(s.freeMouseLook, !uiOpen);
  }
  // 3.0.0: Live damageMode enforcement – immediately clean up JBeam / health when leaving realistic or entering off
  const std::string dmgMode = effectiveDamageMode();
  if (dmgMode != "realistic") {
    if (damageRig) damageRig->repair();
  }
  if (dmgMode == "off") {
    vehicleHealth.reset();
    coolingRepairedSinceImpact = false;
    tyresRepairedSinceImpact = false;
    healthModCache = vehicleHealth.modifiers();
    if (vehicle) vehicle->healthMod = nullptr;
  }
  if (healthPanel) healthPanel->forceRefresh(buildHealthTelemetry());
}

/**
 * The first start: the region the player is in, read from their IP address
 * (ui/geoip.ts) – no permission asked, no prompt, the game simply opens where
 * one is.  Only when no region is chosen yet, and only when the place is in a
 * region that is not the one already loaded; otherwise nothing changes and the
 * site's own map loads as always.  Never throws, never blocks: a slow or
 * refusing service leaves the choice as it was.
 */
Task<void> Game::firstRegionByIp() {
  // (a region is chosen: it stays – 2.0: also the site's own map, once chosen, and the guess is made once only)
  if (!settings.region.empty() || settings.regionAsked) co_return;
  settings.regionAsked = true;
  saveSettings(settings);
  const std::optional<RegionIndex> index = co_await loadRegionIndex(plat::locationBase());
  if (!index || index->regions.empty()) co_return;
  // (a slow or silent service does not hold the loading screen: 2.5 s, then the site's map – the doc's "never blocks")
  Task<IpPlace> asked = ipPlace();
  const double until = plat::nowMs() + 2500;
  while (!asked.done() && plat::nowMs() < until) co_await plat::sleep(100);
  if (!asked.done()) co_return;
  const auto place = co_await asked;
  const Region* region = ipRegion(&*index, place);
  if (!region || region->id == settings.region) co_return;
  settings.region = region->id;
  saveSettings(settings);
}

/**
 * The region chosen in the settings (settings: region): the one of regions.json,
 * ready to hand to loadWorld (the App fetches its files and its tiles by itself);
 * null when none is chosen, or the region is not there (the site's own map is
 * loaded then).
 */
Task<std::optional<Region>> Game::chosenRegion(std::string queryRegion) {
  app.regionLoadError.clear();
  // An explicit ?region=<id> query parameter always beats a stored setting or IP guess.
  std::string id = std::move(queryRegion);
  if (id.empty()) id = URLSearchParams(plat::locationSearch()).get("region").value_or("");
  if (id.empty()) id = settings.region;
  if (id.empty()) co_return std::nullopt;
  const std::optional<RegionIndex> index = co_await loadRegionIndex(plat::locationBase());
  const Region* region = index ? regionById(&*index, id) : nullptr;
  if (!region) {
    if (id == "germany") {
      Region seamlessDe;
      seamlessDe.id = "germany";
      seamlessDe.name = "Germany";
      seamlessDe.seamless = true;
      seamlessDe.worldUrl = "world.json";
      co_return seamlessDe;
    }
    app.regionLoadError = id + ": not listed in regions.json";
    plat::warn("[region] " + id + " is not in regions.json: the site's map is loaded");
    co_return std::nullopt;
  }
  co_return *region;
}

/**
 * Steering by tilting the phone (settings: tiltSteer): on, the phone's left/right
 * tilt drives input.touch.steer instead of the on-screen bar; off, it stops and
 * centres the steer.  `on` is asked for from a gesture (the settings toggle), where
 * iOS asks its permission (ui/tiltsteer.ts).
 */
Task<void> Game::setTiltSteer(bool on) {
  if (!on) {
    if (tilt) tilt->stop();
    tilt = nullptr;
    // (the tilt was the control: let go of it – the screen or the keys take over again)
    input->untouched();
    settings.tiltSteer = false;
    co_return;
  }
  if (tilt) co_return;
  std::unique_ptr<TiltSteer> t = std::make_unique<TiltSteer>([this](double steer) { input->touch.steer = steer; });
  const bool ok = co_await t->start();
  if (!ok) {
    // (no sensors, or the permission refused: the setting goes back off)
    settings.tiltSteer = false;
    co_return;
  }
  tilt = std::move(t);
  // (the tilt is the control now: the input reads touch.steer while it is on, without a touch)
  input->touched();
  settings.tiltSteer = true;
}

void Game::forgetRoads(const std::vector<Edge*>& gone) {
  if (gone.empty()) return;
  nav->forget(gone);
  const std::unordered_set<const Edge*> away(gone.begin(), gone.end());
  // (the HUD keeps a copy of the route's lanes – also after the lesson or the test ended, for its result and beyond)
  std::erase_if(hud->routeLanes, [&away](const Lane* l) { return away.count(l->edge) > 0; });
  // (the roads the rules allow off the route: an address freed may come back as another road)
  for (const Edge* e : gone) allowedEdges.erase(e);
}

void Game::toMenu() {
  cancelPlateEditor();
  closeTreeHeightPopup();
  if (theory) theory->close();
  endWatch(false);
  if (mapReportPick) mapReportPick->stop();   // 2.1.2
  afterPlace = nullptr;
  // (a tour that is left for the menu is kept as far as it was driven)
  if (demo && demo->tour) endDemo("ended");
  // 3.1.3: If returning from a 3D GPS track / saved plan preview, restore the pre-preview location.
  const bool hadPre3d = pre3dTrackReturn_.valid;
  const Pre3dTrackReturn pre3d = pre3dTrackReturn_;
  pre3dTrackReturn_.valid = false;
  if (hadPre3d) {
    spawn = pre3d.spot;
    menuFocus.set(pre3d.spot.x, 0, pre3d.spot.z);
    mpos[0] = pre3d.spot.x;
    mpos[2] = pre3d.spot.z;
    if (pre3d.prevVehicle && !pre3d.prevVehicle->empty() && settings.vehicle != *pre3d.prevVehicle) {
      settings.vehicle = *pre3d.prevVehicle;
      if (const VehicleDef* prevDef = VEHICLES.find(settings.vehicle)) def = prevDef;
    }
  }
  state = "menu";
  // 3.1.3: Keep the main menu steady in landscape unless user opted into main-menu auto-rotation.
  plat::setScreenOrientation(settings.menuAutoRotate ? "auto" : "landscape");
  // (the next step back leaves the page, as a phone's back does: platform/web, plat::backGuard)
  plat::backGuard(false);
  demo = nullptr;
  endTasks();
  if (services) services->end();
  if (crane) crane->dispose();
  crane = nullptr;
  endForklift();
  stopSpecialModes();
  figure->hide();
  if (spawnCars) spawnCars->clear();
  intoParked = false;
  // (the menu of rows places the vehicle chosen anew; the test place is left)
  previewKey = "";
  showOn = false;
  car.root->visible = false;
  for (const auto& [key, model] : models) model->root->visible = false;
  if (planeModel) planeModel->root->visible = false;
  if (carTrailer) carTrailer->group->visible = false;
  if (truck) {
    truck->trailer->visible = false;
  }
  input->enabled = false;
  if (healthPanel) healthPanel->setOpen(false);
  hud->setHudVisible(false);
  if (soundscape300) soundscape300->silence();
  audio->suspend();
  hud->showMenu(app.world->json.spawns);
  // once after an update: what is new (to whoever played an earlier version)
  if (showNewsOnce) {
    showNewsOnce = false;
    hud->showNews([this] { hud->showMenu(app.world->json.spawns); });
  }
  if (!spawn) {
    // show the town behind the menu
    const std::vector<SpawnJson>& spawns = app.world->json.spawns;
    if (!spawns.empty()) menuFocus.set(spawns[0].x, 0, spawns[0].z);
  }
}

/** The model of a vehicle, made the first time it is needed (and the box trailer behind a car, a 7.5-tonner or a bus). */
VehicleModel& Game::ensureModel(const VehicleDef& def) {
  VehicleModel* m = nullptr;
  const auto it = models.find(modelKey(def));
  if (it != models.end()) m = it->second;
  if (!m) {
    m = makeModel(def);
    models[modelKey(def)] = m;
    app.scene->add(m->root);
    if (truck && m == truck) app.scene->add(truck->trailer);
    for (const std::unique_ptr<Mirror>& mirror : m->mirrors) mirror->setEnabled(settings.mirrors != "off");
    if (Mirror* im = m->instructorMirror()) im->setEnabled(settings.mirrors != "off");
    m->setCabinOpacity(settings.cabinOpacity);
    m->setDetail(settings.graphics.vehicleDetail);
  }
  // (the truck of class CE has its own trailer)
  // (and the semi-trailer of the articulated lorry its own: render/semitruck.ts)
  const std::shared_ptr<TowedModel> towed = def.trailer && def.model != "truck" ? towedModel(def.trailer, carTrailer) : carTrailer;
  if (towed != carTrailer) {
    if (carTrailer) app.scene->remove(carTrailer->group);
    carTrailer = towed;
    if (towed) app.scene->add(towed->group);
  }
  return *m;
}

/** A vehicle standing with its engine off: wheels at rest, lamps dark, the handbrake on. */
void Game::parkedVisual(Vehicle& v) {
  CarVisualState& s = visual;
  s.speedKmh = 0;
  s.rpm = 0;
  s.indicator = 0;
  s.hazard = false;
  s.blinkOn = false;
  s.lowBeam = false;
  s.highBeam = false;
  s.handbrake = true;
  s.ignition = false;
  s.engineRunning = false;
  s.abs = false;
  s.steerWheel = 0;
  v.getWheelHeights(wheelY.data());
  for (int i = 0; i < 4; i++) {
    s.wheelSteer[i] = 0;
    s.wheelSpin[i] = 0;
    s.wheelY[i] = wheelY[i];
  }
  s.clutch = 0;
  s.brake = 0;
  s.throttle = 0;
  s.handbrakeLever = 1;
  s.braking = false;
  s.reversing = false;
}

/** The model a kind of vehicle is drawn with – every kind named (a new one cannot end up as somebody else's). */
VehicleModel* Game::makeModel(const VehicleDef& def) {
  const ModelKind& mk = def.model;
  // --- 2.6 lane cars: a real car – its own body round the driving-school car's cabin ---
  if (mk == "car" && !def.body.empty()) {
    if (const CarDims* dims = carModelDims(def.body)) {
      auto c = std::make_unique<PlayerCar>(dims);
      c->root->visible = false;
      vehicleModels.push_back(std::move(c));
      return vehicleModels.back().get();
    }
  }
  // --- lane cars: end ---
  if (mk == "car") return &car;
  std::unique_ptr<VehicleModel> made;
  if (mk == "truck") {
    auto t = std::make_unique<PlayerTruck>();
    truck = t.get();
    made = std::move(t);
  } else if (mk == "truckLight") made = std::make_unique<PlayerTruck>(LIGHT_TRUCK);
  else if (mk == "truckHeavy") made = std::make_unique<PlayerRigid>();
  else if (mk == "semi") made = std::make_unique<PlayerSemi>();
  else if (mk == "bus") made = std::make_unique<PlayerBus>();
  else if (mk == "minibus") made = std::make_unique<PlayerBus>(MINIBUS);
  else if (mk == "tractor") made = std::make_unique<PlayerTractor>();
  else if (mk == "tram") made = std::make_unique<TramCab>();
  else if (mk == "walker") made = std::make_unique<WalkerModel>();
  else if (mk == "motorcycle") {
    bikes.push_back(std::make_unique<PlayerBike>(bikeVariant(def.kind)));
    return bikes.back().get();
  } else if (mk == "bicycle") {
    made = std::make_unique<PlayerBicycle>(def.kind == "ebike");
  }
  // (the aeroplane's model is kept beside these: planeAdapter)
  else if (mk == "towerCrane" || mk == "mobileCrane" || mk == "loaderCrane") {
    craneModels.push_back(makeCraneModel(def.crane.value_or("tower"), lowGraphics(settings.quality) ? "low" : "full"));
    return craneModels.back().get();
  }
  else if (mk == "forklift") made = std::make_unique<ForkliftModel>(lowGraphics(settings.quality) ? "low" : "full");
  if (made) {
    vehicleModels.push_back(std::move(made));
    return vehicleModels.back().get();
  }
  throw std::runtime_error("no model for the vehicle " + def.kind + " (" + mk + ") in this build");
}

/** The vehicle the player sits in: the car or the truck. */
VehicleModel& Game::model() {
  const auto it = models.find(modelKey(*def));
  return it != models.end() ? *it->second : car;
}

PlayerCar* Game::playerCar() { return dynamic_cast<PlayerCar*>(&model()); }   // (2.6 lane cars)

void Game::showModel(bool on) {
  car.root->visible = on && def->model == "car" && def->body.empty();   // (2.6 lane cars: a real car is a model of its own)
  const std::string key = modelKey(*def);
  // (the vehicle left standing when the player got into another stays drawn – game/spawncar.ts)
  for (const auto& [k, model] : models)
    if (model != &car) model->root->visible = (on && k == key) || (spawnCars && spawnCars->keeps(model->root.get()));
  if (carTrailer) {
    carTrailer->group->visible = on && def->trailer && def->model != "truck";
    carTrailer->setTarp(settings.trailerTarp);
  }
  if (truck) {
    truck->trailer->visible = on && def->kind == "truck";
  }
  // (the aeroplane's model is kept beside the others: planeAdapter)
  if (planeModel) planeModel->root->visible = on && key == "plane";
}

}  // namespace fs
