// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7 (begin … stepDrive, the spots – game.ts:2730 … 5155)
#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_map>

#include "audio/audio.h"
#include "audio/profiles.h"
#include "core/geom.h"
#include "core/js.h"
#include "core/threadpool.h"
#include "engine/geometries.h"
#include "render/cabincrew.h"
#include "render/emblem.h"
#include "render/expvehicle.h"
#include "render/vehiclestream.h"
#include "game/game_openables.h"  // (2.6 lane g)
#include "game/address.h"
#include "game/arcadedrive.h"
#include "game/ce.h"
#include "game/clock.h"
#include "game/weather.h"
#include "platform/intl.h"
#include "game/craneplay.h"
#include "game/exam/learnstore.h"
#include "game/faultlog.h"
#include "engine/flycam.h"
#include "game/yardtask.h"
#include "game/forkliftmodes.h"
#include "game/forkliftplay.h"
#include "game/c26.h"
#include "game/game.h"
#include "game/crashinspector.h"
#include "ui/crashinspector.h"
#include "ui/devtools.h"
#include "game/railedit.h"  // (2.4, lane t)
#include "net/online.h"
#include "ui/photoviewer.h"  // 2.4 (lane p)
#include "game/drillplay.h"
#include "game/beamplay.h"
#include "game/timedtransit.h"
#include "render/trams.h"
#include "game/lessonextra.h"
#include "game/lessonplaces.h"
#include "game/testplace.h"
#include "game/nav.h"
#include "game/routeextra.h"
#include "game/routepresets.h"
#include "game/spawncar.h"
#include "game/spawnplace.h"
#include "game/theory.h"
#include "game/theorymode.h"
#include "game/track.h"
#include "game/vehicles.h"
#include "i18n/index.h"
#include "i18n/lessonwords.h"
#include "input/input.h"
#include "platform/plat.h"
#include "render/actors.h"
#include "render/crane.h"
#include "render/far.h"
#include "render/landmarks.h"
#include "render/pedlights.h"
#include "render/props.h"
#include "render/yard.h"
#include "render/semitruck.h"
#include "render/signs.h"
#include "render/plane.h"
#include "render/truck.h"
#include "sim/airfield.h"
#include "sim/autodriver.h"
#include "render/semiautoguide.h"
#include "sim/semiauto.h"
#include "sim/autopilot.h"
#include "sim/borderkpp.h"
#include "physics/flight.h"
#include "physics/collision.h"
#include "sim/follow.h"
#include "sim/ground.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/emergency.h"
#include "sim/traffic.h"
#include "physics/semitrailer.h"
#include "physics/trailer.h"
#include "physics/vehicle/index.h"
#include "ui/bigmap.h"
#include "geo/geolocate.h"
#include "render/windscreen.h"
#include "ui/healthpanel.h"
#include "ui/hud.h"
#include "ui/hud_parts.h"
#include "ui/lessonstart.h"
#include "ui/pathdraw.h"
#include "ui/screentap.h"
#include "input/tiltsteer.h"
#include "input/touchstick.h"
#include "ui/worldtap.h"
#include "world/lanes.h"
#include "world/netindex.h"
#include "world/pedlights.h"
#include "world/routegraph.h"
#include "world/types.h"

namespace fs {

void Game::begin(const std::string& modeAsked, int spawnIdx, bool skipIntro, const AddressHit* addressAsked, const TramStopChoice* stop,
                 const RunwayChoice* runwayAsked) {
  closeTreeHeightPopup();
  plat::setScreenOrientation("auto");
  std::string mode = modeAsked;
  std::optional<AddressHit> address = addressAsked ? std::optional<AddressHit>(*addressAsked) : std::nullopt;
  const std::optional<RunwayChoice> runway = runwayAsked ? std::optional<RunwayChoice>(*runwayAsked) : std::nullopt;
  // (the theory lessons are no drive: a mode of their own on the practice yard)
  if (mode == theory::THEORY_MODE) {
    openTheory();
    return;
  }
  // a set route from the menu (game/routepresets.ts): a drive of one's own from its first place – the route begins once there
  const RoutePreset* preset = presetOfMode(mode);
  if (preset) {
    mode = "free";
    address = AddressHit{.label = routeNameOf(preset->id, settings.lang) ? *routeNameOf(preset->id, settings.lang) /* 2.6 lane x: in the player's language */ : tr("routes." + preset->id + ".name", settings.lang), .street = "", .x = preset->points[0].x, .z = preset->points[0].z, .exact = false};
    wantNet();
  }
  presetPending = preset ? preset->id : "";
  // a lesson on the road: where it takes place, and whether it is driven or watched (ui/lessonstart.ts – game/lessonplaces.ts, lessonwatch.ts)
  // (2.5, G1: the game's own and those of the patches – game/lessonextra.h)
  const LessonDef* lessonAsked = lessonById(mode);
  // --- 2.5, G1: a lesson with a set route (an exam route) begins at the route's first place ---
  if (lessonAsked && !lessonAsked->route.empty() && !address)
    if (const RoutePreset* r = routePreset(lessonAsked->route); r && !r->points.empty()) {
      address = AddressHit{.label = lessonTitle(lessonAsked->id, settings.lang), .street = "", .x = r->points[0].x, .z = r->points[0].z, .exact = false};
      wantNet();
    }
  // --- 2.5, G1: end ---
  // (later: canWatch, watching the lesson – game/lessonwatch.ts, game.ts:2746)
  if (lessonAsked && !lessonChosen && placeKindOf(*lessonAsked)) {
    const std::string lang = settings.lang;
    const std::shared_ptr<dom::El> ask = std::make_shared<dom::El>();
    *ask = lessonStartPanel(
        [lang](const std::string& k, const TrParams& v) { return tr(k, lang, v); }, settings, app.world->json.spawns,
        LessonStartOptions{.title = lessonTitle(lessonAsked->id, lang), .place = !address && placeKindOf(*lessonAsked).has_value(), .watch = false},
        [this, ask, mode, spawnIdx, skipIntro, address, runway] {
          ask->remove();
          saveSettings(settings);
          lessonChosen = true;
          begin(mode, spawnIdx, skipIntro, address ? &*address : nullptr, nullptr, runway ? &*runway : nullptr);
        },
        [ask] { ask->remove(); });
    ui.append(*ask);
    return;
  }
  // (later: watchLesson = lessonChosen && settings.lessonWatch – game.ts:2757)
  lessonChosen = false;
  {
    const VehicleDef* asked = VEHICLES.find(settings.vehicle);
    if (asked && asked->kind == "plane" && !runway && !air && !airAwaited && app.map->pieces) {
      // (a flight asked for by a link before the airfields were read: it begins once they are)
      airAwaited = true;
      [](Game* self, std::string mode, int spawnIdx, bool skipIntro, std::optional<AddressHit> address) -> Task<void> {
        co_await self->app.map->air();
        self->begin(mode, spawnIdx, skipIntro, address ? &*address : nullptr);
      }(this, mode, spawnIdx, skipIntro, address).detach();
      return;
    }
  }
  World& world = *app.world;
  audio->start();
  spawnStreet = address ? address->street : "";
  {
    std::optional<SpawnJson> at = address ? startSpot(*address) : std::nullopt;
    // Ignore a stored address left over from a different region if it falls outside the currently loaded map.
    if (at && app.tiles && !app.tiles->covers(at->x, at->z)) at.reset();
    const std::vector<SpawnJson>& spawns = world.json.spawns;
    if (at) spawn = std::move(at);
    else if (!spawns.empty()) spawn = spawns[static_cast<size_t>(std::max(0, std::min(static_cast<int>(spawns.size()) - 1, spawnIdx)))];
    else {
      SpawnJson none;
      none.kind = "street";
      spawn = none;
    }
  }
  // (into a vehicle parked on the map, or a car of the traffic taken over: where it stands, as it stands)
  if (parkedAt) {
    SpawnJson here;
    here.name = tr("mapPlace", settings.lang);
    here.x = parkedAt->x;
    here.z = parkedAt->z;
    here.yaw = parkedAt->yaw;
    here.kind = "street";
    spawn = here;
    parkedAt.reset();
  }
  // (later: on foot from the stop Baunatal Stadtmitte – game.ts:2775)
  // (the aeroplane: at the end of the runway chosen in the menu – the first of the map's if none was)
  aircraft = nullptr;
  planePending = false;
  ui.removeClass("flying");
  {
    const VehicleDef* asked = VEHICLES.find(settings.vehicle);
    if (asked && asked->kind == "plane") {
      const std::optional<RunwayChoice> r = runway ? runway : firstRunway();
      if (r) {
        SpawnJson at;
        at.name = r->field + " " + r->end;
        at.x = r->x;
        at.z = r->z;
        at.yaw = r->yaw;
        at.kind = "street";
        spawn = at;
        planePending = true;
      }
    }
  }
  // (the tram: at the stop chosen in the menu – and, for a demonstration drive, driving by itself)
  tramStopName = "";
  tramAuto = false;
  {
    const VehicleDef* asked = VEHICLES.find(settings.vehicle);
    const bool isTram = asked && asked->kind == "tram";
    tramAutoPending = mode == "demo" && isTram;
    if (stop && isTram) {
      SpawnJson at;
      at.name = stop->name;
      at.x = stop->x;
      at.z = stop->z;
      at.yaw = 0;
      at.kind = "street";
      spawn = at;
      tramStopName = stop->name;
    }
  }
  // (the test place: on the practice yard, at the west end of the aisle between the models)
  showOn = mode == "show" && yardFrame.has_value();
  if (showOn && yardFrame) {
    const YardFrame& f = *yardFrame;
    const std::array<double, 2> w = f.toWorld(-f.yard.len / 2 + 4, -2);
    // (or, got into one of the models: where it stood – game/showdrive.ts)
    const ShowSpot* at = showSpots.start();
    spawn = at ? SpawnJson{.name = tr("showTitle", settings.lang), .x = at->x, .z = at->z, .yaw = at->yaw, .kind = "street", .rough = false, .g = ""}
               : SpawnJson{.name = tr("showTitle", settings.lang), .x = w[0], .z = w[1], .yaw = f.yawToWorld(-M_PI / 2), .kind = "street", .rough = false, .g = ""};
    if (!at) {
      tipText = tr("showEnter", settings.lang);
      tipUntil = time + 10;
    }
  }
  lesson = lessonById(mode);  // (2.5, G1: with those of the patches)
  // (2.5, G1: the test place the lesson's yard tasks are on – the map's practice yard if none)
  lessonYard.reset();
  if (lesson && !lesson->yard.empty())
    if (const TestPlace* tp = testPlaceById(lesson->yard)) lessonYard = std::make_shared<LessonYard>(*tp);
  demo = nullptr;
  routeWatch = nullptr;
  // (later: wrecked, explosion – game.ts:2815)
  if (walker) leaveWalk();
  footAfterJump = false;
  // (what stood behind the menu goes: the drive places its own vehicle)
  clearPreview();
  menuPreview.reset();
  // (a new drive: a new recording for its replay)
  {
    const VehicleDef* vk = VEHICLES.find(settings.vehicle);
    recorder.clear(vk ? vk->kind : "car");
  }
  // (later: riding, busRide – game.ts:2829)
  // (the bus on a line: its stops from here on)
  busService = lesson && lesson->kind == "bus" ? std::make_unique<BusService>() : nullptr;
  busNav = "";
  railActors->hidden = nullptr;
  // (later: passengerView – game.ts:2835)
  doorT = -1;
  opens.reset(&car);
  fadeEl.removeClass("on");
  // ("demo" and "tour" are free drives that begin with the map open, for planning – the tram's drives by itself at once)
  {
    const VehicleDef* asked = VEHICLES.find(settings.vehicle);
    const bool plane = asked && asked->kind == "plane";
    planeDemoPending = mode == "demo" && plane;
    planDemo = (mode == "demo" || mode == "tour") && !plane;
  }
  hud->canTeleport = !lesson;
  hud->canFinish = !lesson;
  keepClock = false;
  path->breakLine();
  // the car, or the truck with its trailer (class CE)
  // (a lesson for some vehicles only – the yard tasks of class CE, the bus line – with one of them: the one chosen, if it is one)
  {
    const std::optional<std::vector<VehicleKind>>* allowed = lesson ? &lesson->vehicles : nullptr;
    const bool has = allowed && *allowed;
    const VehicleKind kind = lesson && lesson->vehicle ? *lesson->vehicle
                             : has && std::find((*allowed)->begin(), (*allowed)->end(), settings.vehicle) == (*allowed)->end() ? (**allowed)[0]
                                                                                                                            : settings.vehicle;
    const VehicleDef* d = VEHICLES.find(kind);
    def = d ? d : &VEHICLES.at("car");
  }
  // (a tractor may not go on the motorway: its lesson is driven with the car)
  if (def->noMotorway && lesson && lesson->id == "motorway") def = &VEHICLES.at("car");
  // (the vehicles whose models are not in this build yet – the tram, the forklift: Game::makeModel – are driven as the car meanwhile)
  {
    static const std::set<std::string> drawn = {"car", "truck", "truckLight", "truckHeavy", "semi", "bus", "minibus", "tractor", "motorcycle", "bicycle", "walker", "forklift", "tram"};
    if (!drawn.count(def->model) && def->model != "plane" && !def->crane) def = &VEHICLES.at("car");
  }
  // (2.6 lane cars, 2.7.0/3.0.0 Passat B5 GP default when detailed 3D models are active)
  def = &withCarModel(*def, settings.carModel, effectiveExperimentalModels(settings));
  // the tram: at the stop nearest to the place chosen (on the tracks of Kassel and Baunatal)
  tram = nullptr;
  tramAt = std::nullopt;
  tramToTrack = false;
  // (the tracks are read a moment after the map: the stop to start at is found when they are there – tryPlace)
  tramWait = def->kind == "tram" ? time : -1;
  if (def->kind == "tram") hud->canTeleport = false;
  // (ways for the truck with its trailer avoid turns that double back within a few metres)
  lanes->longVehicle = def->long_;
  lanes->noMotorway = def->noMotorway;
  routeFor.noMotorway = def->noMotorway;
  // (the fuel in the tank, the dirt – and a truck's goods in its physics: game/serviceworld.ts)
  services->fuelSim = settings.fuelSim;   // 2.1.3
  VehicleSpec spec = services->begin(*def, def->spec(arcadeTransmission(settings.arcadeDrive, settings.transmission), powerOf(*def, settings.powers)), !lesson && mode == "free");
  if (def->model == "car" && !settings.tuning.empty()) spec = applyTuning(spec, TuningSpec::parse(settings.tuning));
  arcadeDrive->reset();
  vehicle = std::make_unique<Vehicle>(spec, driveGround());
  vehicle->awdActive = spec.awd;
  // a new drive begins with a whole vehicle: what the last one's crashes bent (a suspension arm that pulls the
  // steering to one side, a blown tyre, a leaking radiator) is not carried over – nor is its crumpled body
  busLineRef.clear();
  busLineTo.clear();
  vehicleHealth.reset();
  healthModCache = vehicleHealth.modifiers();
  coolingRepairedSinceImpact = false;
  tyresRepairedSinceImpact = false;
  if (damageRig) damageRig->repair();
  // 3.0.0 Pro: a new drive starts a fresh crash timeline; exit inspect mode cleanly first.
  if (crashInspectorPanel && crashInspectorPanel->isOpen()) crashInspectorPanel->setOpen(false);
  if (crashInspector) {
    if (crashInspector->isInspecting()) crashInspector->exitInspectMode();
    crashInspector->clear();
    if (damageRig) crashInspector->attachRig(damageRig.get());
    crashInspector->startRecording(true);
  }
  if (crashInspectorBtn) crashInspectorBtn.hidden(true);
  crashInspectCamReady_ = false;
  wading->reset();
  // the sound of this kind of vehicle (its engine's revs – the tram and the aeroplane have their own)
  audio->setVehicle(def->model == "bicycle" ? SoundKind::OnFoot : soundKindOf(def->kind), spec);
  // (the aeroplane's model is kept beside the road vehicles': planeAdapter)
  if (def->model == "plane") planeAdapter();
  else ensureModel(*def);
  if (PlayerCar* pc = playerCar()) {
    TuningSpec ts = TuningSpec::parse(settings.tuning);
    if (!settings.emblem.isStock() || !settings.emblem.custom2dName.empty() || !settings.emblem.custom3dName.empty()) {
      ts.emblem = settings.emblem;
    }
    if (ts.emblem.preset == "custom_2d" || ts.emblem.preset == "custom_3d") {
      emblem::loadStoredBlobs().detach();
    }
    if (!tuningKit) tuningKit = std::make_unique<TuningKitRig>();
    tuningKit->apply(pc, ts);
  }
  trailer = def->trailer ? makeTrailer(*def->trailer, *ground) : nullptr;
  linkTowed(carTrailer.get(), trailer.get());
  if (carTrailer) carTrailer->setTarp(settings.trailerTarp);
  hud->gearbox(spec.transmission == "automatic" && ((def->model != "car" && def->model != "motorcycle") || settings.arcadeDrive) ? std::optional<Transmission>("automatic") : std::nullopt);
  endTasks();
  // the camera stands further back for 16 m of vehicle
  input->c.lookZoom = def->zoom;
  input->zoomMax = def->zoomMax;
  collider->setShape(def->circles, def->radius);
  rules->setVehicle(def->caps ? std::optional<RuleMonitor::Caps>(RuleMonitor::Caps{def->caps->rural, def->caps->motorway}) : std::nullopt, def->capFault, def->heavy, def->noMotorway);
  editorVehicle(*def);
  taskFailed = false;
  // (later: lessonWatch: the car drives the lesson by itself – game.ts:2879)
  // a lesson in a real place (game/lessonplaces.ts): from the district chosen – the place itself is looked for once the roads round it are there
  placeGoal = nullptr;
  placeSearch = lesson && !address && spawn ? lessonStart(*lesson, settings.lessonPlace, settings.lessonArea ? &*settings.lessonArea : nullptr, world.json.spawns, *spawn) : std::nullopt;
  if (placeSearch) {
    spawn = placeSearch->spawn;
    if (placeSearch->kind == "area") placeSearch = std::nullopt;
  }
  roadSpawn = spawn;
  tasksLeft = isTruck() && yardFrame && lesson && lesson->tasks ? *lesson->tasks : std::vector<TaskId>{};
  taskCount = static_cast<int>(tasksLeft.size());
  if (!tasksLeft.empty()) nextTask();
  else if (def->long_ && !address && spawn) spawn = truckSpot(*spawn);
  // the basic tasks of class B: on the practice yard, one after the other (game/drillplay.ts)
  drill = nullptr;
  if (lesson && lesson->drills && (yardFrame || lessonYard)) drillBegin(*lesson->drills);  // (2.5, G1: or on a test place)
  // a crane: its free drive is the work on the construction site (game/craneplay.ts) – from the depot, the tower crane on its base
  if (crane) crane->dispose();
  crane = nullptr;
  if (def->crane && !lesson && (mode == "free" || mode == "crane" || *def->crane == "tower")) {
    crane = makeCraneWork(*def->crane);
    const std::optional<CranePlace> at = craneStart(*def->crane, yardFrame ? &*yardFrame : nullptr);
    if (at) spawn = SpawnJson{.name = tr("craneSite", settings.lang), .x = at->x, .z = at->z, .yaw = at->yaw, .kind = "street"};
    showOn = false;
    rules->yard = true;
    hud->canTeleport = false;
  }
  // the forklift (game/forkliftplay.ts): "Forklift work" on its place on the practice yard – any other way to play
  // a free drive where the menu put it (the place, the address, the test place); its camera from the side at first
  endForklift();
  if (def->kind == "forklift") {
    const bool work = mode == FORK_WORK_MODE && !lesson;
    forklift = makeForkliftWork(work);
    const std::optional<ForkPlace> at = work ? forkliftStart(yardFrame ? &*yardFrame : nullptr) : std::nullopt;
    if (at) spawn = SpawnJson{.name = tr("forkPlace", settings.lang), .x = at->x, .z = at->z, .yaw = at->yaw, .kind = "street", .rough = false, .g = ""};
    if (work) {
      showOn = false;
      rules->yard = true;
    }
    hud->canTeleport = false;
    forkView();
  }
  input->setSteering(spec.wheelbase, spec.maxWheelAngle, SteerSpec(spec));
  input->setAutomatic(spec.transmission == "automatic");
  Controls& c = input->c;
  // a free drive starts ready to go: in gear (D1), no handbrake, held still
  // until the driver gives gas or the brake.  Lessons and exams keep the full
  // programme – the handbrake on, released by the driver (the lesson says so).
  const bool freeGo = !lesson && mode == "free";
  spawnHold = freeGo;
  c.handbrake = freeGo ? 0 : 1;
  if (freeGo && spec.transmission == "automatic") c.gear = 1;   // (D1: the selector in drive)
  c.ignition = true;
  c.indicator = 0;
  c.hazard = false;
  // the basics lesson starts with a cold car; everything else is ready to go
  const bool cold = lesson && lesson->kind == "basics";
  // (on a motorcycle there is no belt: the helmet is on)
  c.seatbelt = !cold || def->model == "motorcycle" || def->model == "bicycle";
  vehicle->resetDrivetrain(!cold);
  rules->reset();
  hud->clearNotices();
  rules->strict = lesson && lesson->kind == "exam";
  traffic->clear();
  rail->clear();
  nav->clear();
  targetIdx = 0;
  basicsStep = 0;
  visited.clear();
  failT = -1;
  homeEdge = -1;
  state = "placing";
  showModel(false);
  hud->showLoading(tr("loadingTiles", settings.lang));
  const std::string lang = settings.lang;
  const std::optional<VehicleDef::Caps>& caps = def->caps;
  const std::string note = lesson && lesson->kind == "route" && (caps || def->noMotorway)
                               ? (caps ? tr("lesson.capNote", lang, {{"vehicle", tr(def->name, lang)}, {"rural", caps->rural}, {"motorway", caps->motorway}})
                                       : tr("lesson.slowNote", lang, {{"vehicle", tr(def->name, lang)}, {"max", def->governed}})) +
                                     " "
                               : "";
  pendingIntro = lesson && !skipIntro ? std::optional<PendingIntro>(PendingIntro{lessonTitle(lesson->id, lang), note + lessonIntro(lesson->id, lang)}) : std::nullopt;
}

/** Called every frame while waiting for the terrain under the start point. */
void Game::tryPlace() {
  if (tramWait >= 0) {
    // the tram: at the stop nearest to the place chosen – once the tracks are read
    if (rail->net.paths.empty()) {
      if (time - tramWait > 40) {
        tramWait = -1;
        hud->message(tr("tramNoTracks", settings.lang));
        toMenu();
      }
      return;
    }
    tramWait = -1;
    std::optional<TramStart> at;
    if (tramToTrack) {
      // (a jump on the big map: onto the track nearest the place – 2.1.2)
      if (const std::optional<TrackSpot> t = nearestTrack(*rail, spawn->x, spawn->z, 150, {RAIL_TRAM, RAIL_LIGHT}, spawn->yaw)) at = TramStart{t->path, t->s, t->dir, t->x, t->z};
      tramToTrack = false;
    }
    if (!at) at = tramStart(*rail, spawn->x, spawn->z, {RAIL_TRAM, RAIL_LIGHT}, tramStopName);
    if (at) {
      RailSample smp;
      rail->net.sample(at->path, at->s, smp);
      tramAt = at;
      SpawnJson sp = *spawn;
      sp.x = at->x;
      sp.z = at->z;
      sp.yaw = std::atan2(-smp.tx * at->dir, -smp.tz * at->dir);
      sp.rough = false;
      spawn = sp;
      spawnStreet = "";
    } else {
      // (a map without tram tracks)
      hud->message(tr("tramNoTracks", settings.lang));
      toMenu();
      return;
    }
  }
  auto updateLoadingHud = [&](double sx, double sz, double nearR, double roadProg, bool roadReady, bool forPlane) {
    int haveNear = 0, totalNear = 0;
    const double nearTileProg = app.tiles->progressAround(sx, sz, nearR, &haveNear, &totalNear);
    const double tileProg = looping ? nearTileProg : app.tiles->progress;
    const double overall = (!forPlane && app.map->pieces) ? (0.35 * roadProg + 0.65 * tileProg) : tileProg;

    // Warm landmark manifest and player 3D vehicle GLB in parallel during placement so they are ready sooner.
    const PolyHavenTier tier = effectivePolyHavenTier(settings);
    const bool lmActive = landmarks && tier >= PolyHavenTier::Simplified;
    if (lmActive && !landmarks->isManifestLoaded()) {
      landmarks->setInteractive(looping);
      landmarks->update(sx, sz, *app.tiles, true, (tier == PolyHavenTier::Simplified) ? 1.15 : 1.50, 0.0, 0.0, looping);
    }
    std::string playerAsset;
    if (expvehicle::enabled() && def) {
      playerAsset = VehicleStream::fleetAssetId(def->model, settings.carModel);
      if (!playerAsset.empty()) VehicleStream::get().request(playerAsset, ModelLod::Full);
    }

    const int inflightTiles = static_cast<int>(app.tiles->inflightCount());
    const int pendingBuilds = static_cast<int>(app.tiles->pendingBuildCount());
    const int roadInflight = app.map->pieces ? static_cast<int>(app.map->inflightCount()) : 0;
    const int lmInflight = lmActive ? static_cast<int>(landmarks->stats().inflightFetches) : 0;
    const int vehInflight = VehicleStream::get().inflightCount();
    const int activeReqs = inflightTiles + roadInflight + lmInflight + vehInflight;
    const MapLoader::ChunkDiag rdiag = app.map->pieces ? app.map->diagnostics(sx, sz, 1500) : MapLoader::ChunkDiag{};

    hud->setLoadingTelemetry("", 0.0, activeReqs, -1.0);
    hud->setLoadingSubsystem("engine", 1.0, "Runtime ready");
    {
      const int shownHave = looping ? haveNear : app.tiles->loadedInView();
      const int shownTot = std::max(1, looping ? totalNear : app.tiles->wantedTotal());
      std::string det = "FSB tiles " + std::to_string(shownHave) + "/" + std::to_string(shownTot);
      if (pendingBuilds > 0) det += " · building " + std::to_string(pendingBuilds);
      hud->setLoadingSubsystem("terrain", tileProg, det);
    }
    hud->setLoadingSubsystem("roads", roadReady ? 1.0 : roadProg,
                             roadReady ? "Road graph & signs ready" : rdiag.chipDetail);
    if (!lmActive) {
      hud->setLoadingSubsystem("landmarks", 1.0, "Standard preset");
    } else if (!landmarks->isManifestLoaded()) {
      hud->setLoadingSubsystem("landmarks", 0.25, "Fetching manifest…");
    } else {
      const auto st = landmarks->stats();
      const std::string det = st.loadedBuildings > 0 ? ("Loaded " + std::to_string(st.loadedBuildings) + " nearby")
                                                     : (!roadReady ? "Manifest ready (waiting for roads)" : "Manifest ready");
      hud->setLoadingSubsystem("landmarks", st.loadedBuildings > 0 ? 1.0 : 0.75, det);
    }
    if (!expvehicle::enabled() || playerAsset.empty()) {
      hud->setLoadingSubsystem("vehicles", 1.0, "Vehicle ready");
    } else if (VehicleStream::get().hasCached(playerAsset, ModelLod::Full) || VehicleStream::get().hasCached(playerAsset, ModelLod::Mid)) {
      hud->setLoadingSubsystem("vehicles", 1.0, "3D vehicle ready");
    } else {
      hud->setLoadingSubsystem("vehicles", 0.45, "Streaming 3D vehicle…");
    }
    hud->setLoadingSubsystem("transit", (stops || rail) ? 1.0 : 0.5, (stops || rail) ? "Live transit ready" : "Connecting live transit");

    // Populate structured live diagnostics for the Telemetry drawer and Copy Report button.
    {
      std::string diag;
      diag += "Spawn: (" + jsStr(jsRound(sx)) + ", " + jsStr(jsRound(sz)) + ") · Workers: " + std::to_string(threadPoolWorkers()) +
              " · Frame errors: " + std::to_string(frameFailures) + "\n";
      if (!roadReady && app.map->pieces) {
        diag += "Roads (" + std::to_string(rdiag.ready) + "/" + std::to_string(rdiag.total) + ", work batches=" +
                std::to_string(rdiag.workBatches) + "):\n";
        for (const std::string& ln : rdiag.pendingLines) diag += "  " + ln + "\n";
      } else {
        diag += "Roads: ready (" + std::to_string(app.world->allEdges.size()) + " edges, " +
                std::to_string(app.world->allNodes.size()) + " nodes)\n";
      }
      const std::vector<std::string> tileLines = app.tiles->diagnosticLines(sx, sz, nearR);
      if (!tileLines.empty()) {
        diag += "Terrain tiles (inflight=" + std::to_string(inflightTiles) + ", building=" + std::to_string(pendingBuilds) + "):\n";
        for (const std::string& ln : tileLines) diag += "  " + ln + "\n";
      } else {
        diag += "Terrain tiles: nearby ready (" + std::to_string(app.tiles->tiles.size()) + " loaded)\n";
      }
      if (lmActive) {
        const auto st = landmarks->stats();
        diag += "Landmarks: manifest=" + std::string(landmarks->isManifestLoaded() ? "ok" : "pending") +
                ", loaded=" + std::to_string(st.loadedBuildings) + ", inflight=" + std::to_string(st.inflightFetches) + "\n";
      }
      hud->setLoadingDiagnostics(diag);
    }

    if (!forPlane && !roadReady) {
      std::string stageMsg = "Streaming road network (" + std::to_string(static_cast<int>(std::lround(roadProg * 100.0))) + "%)";
      if (!rdiag.chipDetail.empty()) stageMsg += " — " + rdiag.chipDetail;
      hud->setLoadingStage(stageMsg);
    } else if (tileProg < 0.999) {
      const int shownHave = looping ? haveNear : app.tiles->loadedInView();
      const int shownTot = std::max(1, looping ? totalNear : app.tiles->wantedTotal());
      if (pendingBuilds > 0) {
        hud->setLoadingStage("Building 3D terrain tiles (" + std::to_string(shownHave) + "/" + std::to_string(shownTot) + ", " +
                             std::to_string(pendingBuilds) + " meshing)…");
      } else {
        hud->setLoadingStage("Downloading nearby FSB tiles (" + std::to_string(shownHave) + "/" + std::to_string(shownTot) + ")…");
      }
    } else {
      hud->setLoadingStage("Placing vehicle & entering the city…");
    }
    hud->setLoadingProgress(overall);
    loadWatch(overall, sx, sz);
  };

  if (planePending) {
    // the aeroplane: on its wheels at the end of the runway, once the ground there is there
    const SpawnJson p = *spawn;
    const double nearR = std::min(app.tiles->viewRadius, 900.0);
    updateLoadingHud(p.x, p.z, nearR, 1.0, true, true);
    const bool ready = looping ? (!std::isnan(app.tiles->heightAt(p.x, p.z)) && app.tiles->readyAround(p.x, p.z, nearR))
                               : (!std::isnan(app.tiles->heightAt(p.x, p.z)) && app.tiles->settled());
    if (!ready) return;
    planePending = false;
    if (airAgl > 0) startPlaneAir(p, airAgl);
    else startPlane(p);
    return;
  }
  SpawnJson sp = *spawn;
  const double nearR = std::min(app.tiles->viewRadius, 650.0);
  const double roadProg = app.map->pieces ? app.map->progress(sp.x, sp.z, 1500) : 1.0;
  const bool roadReady = app.map->ready(sp.x, sp.z, 1500);
  updateLoadingHud(sp.x, sp.z, nearR, roadProg, roadReady, false);
  // (the roads around the place: without them there is no lane to stand in, and nothing to drive on)
  if (!roadReady) return;
  // a lesson in a real place: now that the roads round the district are there, the place itself (game/lessonplaces.ts)
  if (placeSearch && !task) {
    const LessonStart ps = *placeSearch;
    const double radius = searchRadius(ps.kind);
    if (radius > 1500 && !app.map->ready(sp.x, sp.z, radius + 200)) return;
    placeSearch = std::nullopt;
    const std::optional<LessonSpot> at = findLessonPlace(*app.world, *lanes, ps.kind, sp.x, sp.z, PlaceOptions{.usable = usableLane()});
    if (at) {
      placeGoal = at->goal;
      SpawnJson found;
      found.name = at->name;
      found.x = at->x;
      found.z = at->z;
      found.yaw = at->yaw;
      found.kind = "street";
      sp = found;
      spawn = roadSpawn = sp;
    } else {
      // (nothing fits there: where the player chose to start)
      sp = ps.fallback;
      spawn = roadSpawn = sp;
      hud->message(tr("lessonPlace.none", settings.lang));
    }
    if (!app.map->ready(sp.x, sp.z, 1500)) return;
  }
  if (sp.rough) {
    // chosen on the overview of the map: now that the roads are there, into a lane of the road meant
    // (or at an address before any roads were known: then from the house to its street)
    std::optional<SpawnJson> exact = findRoadSpot(*app.world, *lanes, sp.x, sp.z, spawnStreet, 230, usableLane());
    // Rural / synthesized fallback spawns (e.g. Nordic regions with spawns: []) may sit further than 230 m from the nearest road.
    if (!exact && spawnStreet.empty()) exact = findRoadSpot(*app.world, *lanes, sp.x, sp.z, "", 2500, usableLane());
    if (exact) {
      exact->name = sp.name;
      sp = *exact;
    } else sp.rough = false;
    spawn = sp;
  }
  const double ty = app.tiles->heightAt(sp.x, sp.z);
  const bool tilesReady = looping ? (!std::isnan(ty) && app.tiles->readyAround(sp.x, sp.z, nearR))
                                  : (!std::isnan(ty) && app.tiles->settled());
  if (!tilesReady) return;
  // "place precisely": at the very place chosen, facing along the road nearest – or the nearest free place round it
  if (isExactSpot(sp)) {
    const Place fit = fitExact(Place{sp.x, sp.z, sp.yaw}, def->outline);
    sp.x = fit.x;
    sp.z = fit.z;
    sp.yaw = fit.yaw;
    sp.rough = false;
    spawn = sp;
  }
  double y = footGround(sp.x, sp.z, ty + 3);
  if (std::isnan(y)) y = ty;
  // the practice yard is laid out over the field as soon as the ground under it is there
  if (task && !task->laid) task->laid = yardScene->show(*yardFrame, task->run->layout, [this](double x, double z) { return app.tiles->heightAt(x, z); });
  Place place{sp.x, sp.z, sp.yaw};
  // (never into a wall or onto a post: then the nearest free place in a lane instead)
  if (!task && !drill && (collider->blocked(sp.x, y, sp.z, sp.yaw, 0.05) ||
                (!crane && !(forklift && forklift->siteOn) && inBuilding(sp.x, sp.z, sp.yaw, def->outline, [this](double x, double z) { return spawnCars->footprints.inside(x, z); })))) {
    const std::optional<Spot> freeAt = freeSpot(sp.x, sp.z, sp.yaw, 0);
    if (freeAt) {
      place = Place{freeAt->x, freeAt->z, freeAt->yaw};
      y = freeAt->y;
    }
  }
  vehicle->teleport(place.x, y + 0.02, place.z, place.yaw);
  if (trailer) trailer->coupleBehind(*vehicle);
  lastGood = GoodSpot{{place.x, y, place.z, place.yaw}, 0};
  countryAnnounced = false;
  syncCountryAt(place.x, place.z, true);
  // (on foot first – not on the yard of the class CE tasks, not when the car is to drive by itself)
  // (later: lessonWatch – game.ts:3051)
  walkPending = settings.startOutside && !task && !drill && !planDemo && !walker && def->kind != "tram" && def->kind != "pedestrian" && !crane && !forklift && !intoParked;
  intoParked = false;
  footPending = def->kind == "pedestrian";
  if (tramAt) {
    // the player's tram, its front at the stop's mark (the other way round if it does not fit behind it there)
    const TramStart at = *tramAt;
    tramAt = std::nullopt;
    const TramSet set = settings.tramSet;
    RailVehicle* rv = rail->spawnAt(at.path, at.s, at.dir, 0, set);
    if (!rv) rv = rail->spawnAt(at.path, at.s, at.dir > 0 ? -1 : 1, 0, set);
    if (rv) {
      tram = std::make_unique<TramDriver>(*rail, *rv, *app.world, *signals);
      // a line that calls at this stop: the switches are set for it unless the indicator asks for another way
      rail->assignLine(*rv, tramLineRef);
      tramLineRef = "";
      placeTramProxy();
      tramAuto = tramAutoPending;
      tramTake = 0;
      tramHeld = false;
      // (the handbrake is the tram's emergency brake: not on when the drive begins at the stop)
      input->c.handbrake = 0;
      // the drive begins with the pantograph down: it is raised first (the demonstration drive does that by itself)
      tram->panto = 0;
      tram->pantoUp = false;
      rv->panto = 0;
    }
  }
  camSnap = true;
  showModel(true);
  if (borderKpp && borderKppDemoPending && vehicle) {
    borderKppDemoPending = false;
    vehicle->getModelPosition(mpos.data());
    const double sy = std::sin(vehicle->yaw);
    const double cy = std::cos(vehicle->yaw);
    const double fx = -sy;
    const double fz = -cy;
    const double rx = cy;
    const double rz = -sy;
    // Align Lane 0 (PKW / EU) directly ahead of the vehicle at 30 m approach distance.
    const double kx = mpos[0] + fx * 30.0 - rx * KppLayout::LANE_X[0];
    const double kz = mpos[2] + fz * 30.0 - rz * KppLayout::LANE_X[0];
    const double ky = groundHeight(kx, kz);
    borderKpp->placeDemoCheckpoint(kx, std::isfinite(ky) ? ky : mpos[1], kz, vehicle->yaw, borderKppDemoId, KppKind::FullCustoms);
  }
  if (!keepClock) {
    startOdo = vehicle->odometer;
    startTime = time;
  }
  keepClock = false;
  if (pendingIntro) {
    state = "intro";
    const PendingIntro intro = *pendingIntro;
    pendingIntro = std::nullopt;
    hud->showIntro(intro.title, intro.text, [this] { resume(); });
  }
  else if (services->startScene(*vehicle, model(), [this] { resume(); })) state = "intro";
  else resume();
  if (planDemo && state == "drive") {
    planDemo = false;
    openMap();
    bigMap->plan();
  }
  if (afterPlace && state == "drive") {
    const std::function<void()> f = afterPlace;
    afterPlace = nullptr;
    f();
  }
}

void Game::loadWatch(double share, double x, double z) {
  // (a new loading screen: a new watch)
  if (hud->loadingRun != loadRun) {
    loadRun = hud->loadingRun;
    loadBest = share;
    loadSince = time;
    loadStuck = "";
  }
  if (share > loadBest + 1e-4) {
    loadBest = share;
    loadSince = time;
    // (it moves again: what was said of it is not true any more)
    if (loadStuck == "slow") {
      loadStuck = "";
      hud->loadingStuck("", {});
    }
  }
  TileManager& tiles = *app.tiles;
  const MapLoader::ChunkDiag rdiag = app.map && app.map->pieces ? app.map->diagnostics(x, z, 1500) : MapLoader::ChunkDiag{};
  const std::string why = !tiles.covers(x, z) ? "outside" : tiles.lost(x, z) ? "failed" : time - loadSince > LOAD_STALL_S ? "slow" : "";
  if (why.empty() || why == loadStuck) return;
  loadStuck = why;
  const std::string lang = settings.lang;
  std::vector<std::pair<std::string, std::function<void()>>> ways;
  if (why == "slow" || why == "failed")
    ways.push_back({tr("loadStuck.retry", lang), [this] {
                      app.tiles->retry();
                      if (app.map) app.map->retry();
                      loadSince = time;
                      loadStuck = "";
                      hud->loadingStuck("", {});
                    }});
  if (why == "slow")
    ways.push_back({tr("loadStuck.wait", lang), [this] {
                      loadSince = time;
                      loadStuck = "";
                      hud->loadingStuck("", {});
                    }});
  ways.push_back({"Copy debug report", [this] {
                    const std::string rep = hud->loadingReport();
                    plat::copyText(rep);
                    plat::warn(rep);
                  }});
  // (the map's own start place lies on it; a lesson begins anew there, its place asked again)
  if (!app.world->json.spawns.empty())
    ways.push_back({tr("loadStuck.home", lang), [this] {
                      const std::string mode = lesson ? lesson->id : "free";
                      toMenu();
                      begin(mode, 0, true);
                    }});
  ways.push_back({tr("loadStuck.menu", lang), [this] { toMenu(); }});
  std::string msg = tr("loadStuck." + why, lang, {{"s", static_cast<int>(LOAD_STALL_S)}});
  if (!rdiag.pendingLines.empty()) {
    msg += " (" + rdiag.pendingLines.front() + ")";
  } else {
    const std::vector<std::string> tl = tiles.diagnosticLines(x, z, std::min(tiles.viewRadius, 650.0));
    if (!tl.empty()) msg += " (" + tl.front() + ")";
  }
  hud->loadingStuck(msg, ways);
  hud->openLoadingDrawer();
  plat::warn("[loading] the surroundings of " + jsStr(jsRound(x)) + ", " + jsStr(jsRound(z)) + " do not come: " + why + "\n" + hud->loadingReport());
}

void Game::resume() {
  cancelPlateEditor();
  hud->hideOverlay();
  hud->setHudVisible(true);
  input->enabled = true;
  audio->start();
  state = "drive";
  // (the phone's back button now asks before it leaves the drive: platform/web, plat::backGuard)
  plat::backGuard(true);
  app.canvas.focus();
  // the drive begins on foot beside the vehicle (once, when it is first placed)
  if (walkPending) {
    walkPending = false;
    startOnFoot();
  }
  if (footPending) {
    footPending = false;
    startPedestrian();
  }
  if (footAfterJump) {
    footAfterJump = false;
    if (!walker) enterWalk();
  }
}

/** Where the world loads round: the vehicle – or somebody who walked away from it. */
std::array<double, 2> Game::focus() {
  if (watcher) return watcher->focus();
  // (2.2: the world editor: the world loads round where its view looks)
  if (state == "edit" && editorShell) return editorFocus();
  // (the developer's view: the world loads round the camera)
  if (cameraMode == "dev") return {free.pos.x, free.pos.z};
  // (the flying camera: the world loads round it – game/flycam.ts)
  if (flyFree() && fly->ready) return {fly->x, fly->z};
  const OnFoot* w = walker.get();
  return w && walkerAway() ? std::array<double, 2>{w->x, w->z} : std::array<double, 2>{mpos[0], mpos[2]};
}

void Game::pause() {
  if (state != "drive") return;
  cancelPlateEditor();
  closeTreeHeightPopup();
  state = "pause";
  input->enabled = false;
  if (soundscape300) soundscape300->silence();
  audio->suspend();
  path->save();
  offerReplay();
  hud->showPause();
}

/** The world's moment was set anew (the arcade mode): what keeps to the clock catches up. */
void Game::clockJumped() {
  rail->resync();
  resyncBuses(*traffic);
  sunPlacedAt = -1;
  updateSun();
}

/**
 * The sun: where it stands at the world's moment when the arcade mode set
 * another one (or the settings ask for the real daylight) – otherwise the
 * fair afternoon the game has always had.
 */
void Game::updateSun() {
  // 3.0.0 Pro DevTools: manual sun override (sliders with Auto off)
  if (devTools && !devTools->toggles().sunAuto) return;
  // --- 2.6 lane c: a movie has the world's clock run by its pictures – that alone does not move the sun (game_movie.cpp) ---
  const bool movieClock = c26 && c26->movie.on && c26->movie.keepsSun;
  const bool own = (!gameClock.real() && !movieClock) || settings.daylight == "clock";
  // --- end 2.6 lane c ---
  const double ms = gameClock.ms();
  if (own) {
    if (sunPlacedAt >= 0 && std::abs(ms - sunPlacedAt) < 20000) return;
    sunPlacedAt = ms;
    const SunPlace sun = sunAt(ms);
    // (below the horizon the night is not black: the sky keeps some light, as on a clear night in town)
    app.sky.setSun(std::max(sun.elevation, -6.0), sun.azimuth);
    beams->sunElevation = sun.elevation;
  } else if (sunPlacedAt != -2) {
    sunPlacedAt = -2;
    app.sky.setSun(52, 215);
    beams->sunElevation = 52;
  }
}

void Game::finish(bool byPlayer) {
  path->save();
  // (2.1.3: ended by the player, the drive may go on – its demonstration, tour and tasks are kept until the menu ends them: toMenu)
  if (!byPlayer) {
    if (demo && demo->tour) endDemo("ended");
    demo = nullptr;
  }
  const LessonDef* l = lesson;
  const bool exam = l && l->kind == "exam";
  const bool failed = rules->failed() || rules->points() >= 10 || taskFailed;
  const bool judged = taskCount > 0 || drill != nullptr;
  if (!byPlayer) endTasks();
  state = "result";
  input->enabled = false;
  if (soundscape300) soundscape300->silence();
  audio->suspend();
  hud->setHudVisible(false);
  lastResult = std::make_unique<ResultSummary>();
  lastResult->title = l ? lessonTitle(l->id, settings.lang) : tr(crane ? "craneWork" : forklift ? "forkWork" : "free", settings.lang);
  if (crane) {
    if (std::optional<dom::El> extra = crane->resultNode()) lastResult->extra = *extra;
  } else if (forklift) {
    if (std::optional<dom::El> extra = forklift->resultNode()) lastResult->extra = *extra;
  } else if (drill) {
    if (std::optional<dom::El> extra = drill->resultNode()) lastResult->extra = *extra;
  }
  lastResult->exam = exam || judged;
  lastResult->passed = !failed;
  lastResult->log = rules->log;
  lastResult->points = rules->points();
  lastResult->distanceKm = (vehicle->odometer - startOdo) / 1000;
  lastResult->minutes = (time - startTime) / 60;
  lastResult->canContinue = byPlayer && !l;   // 2.1.3
  // how the lesson ended, for the lesson log (game/exam/learnstore.ts – ui/learn.ts)
  offerReplay();
  if (l) {
    std::vector<DrillTry> tries;
    if (drill)
      for (const DrillResult& r : drill->results) tries.push_back(DrillTry{.id = r.id, .stars = double(r.stars), .failed = r.failed});
    noteLessonEnd(l->id, !failed, rules->points(), tries);
  }
  hud->showResult(*lastResult);
}

void Game::continueDrive() {
  if (state != "result" || !lastResult || !lastResult->canContinue) return;
  lastResult = nullptr;
  resume();
}

int Game::backPressed() {
  // (what the phone's step back did, for the page: platform/web/library_fahrsim.js asks here)
  // 3.0.0: the live license plate editor modal closes first (Cancel, leaving the plate unchanged)
  if (plateEditorOpen()) {
    cancelPlateEditor();
    return 1;
  }
  // 3.0.0 Pro: Crash Inspector panel closes first
  if (crashInspectorPanel && crashInspectorPanel->isOpen()) {
    crashInspectorPanel->setOpen(false);
    return 1;
  }
  // 2.4 (lane p): a photo over the map closes first
  if (healthPanel && healthPanel->isOpen()) {
    healthPanel->setOpen(false);
    return 1;
  }
  if (state == "map" && online && online->viewer && !online->viewer->closed()) {
    online->viewer->close();
    return 1;
  }
  if (state == "map") {
    closeMap();
    return state == "menu" ? 2 : 1;
  }
  if (state == "pause") {
    resume();
    return 1;
  }
  // 2.4 (lane r): the reality view closes, back to the pause menu it came from
  if (state == "reality") {
    closeReality();
    return 1;
  }
  // (watching a tram or a bus: back ends the watching, as its own bar's button does)
  if (watcher) {
    endWatch(false);
    return state == "drive" || state == "pause" ? 1 : 2;
  }
  if (state != "drive") return 0;
  if (settings.confirmBack && !plat::confirm(tr("backAsk", settings.lang))) return 1;
  toMenu();
  return 2;
}

void Game::onAction(const std::string& a) {
  // License plate editor modal: Escape/back cancels it and no game action fires while typing.
  if (plateEditorOpen()) {
    if (a == "pause" || a == "back") cancelPlateEditor();
    return;
  }
  // F2: the whole display hidden or shown again – in any state
  if (a == "hud") {
    if (hud->view) hud->view->toggleHud();
    return;
  }
  // the back button (the phone's, or Escape's cousin): close what is open, else ask before leaving (issue #4 item 2)
  if (a == "back") {
    backPressed();
    return;
  }
  // 3.0.0 Pro: Engine DevTools toggle (F11)
  if (a == "devTools") {
    if (devTools) devTools->toggle();
    return;
  }
  // 3.0.0 Pro: Crash Destruction Inspector toggle (F12 / Shift+F8)
  if (a == "crashInspector") {
    if (crashInspectorPanel) {
      if (crashInspector) {
        if (damageRig && crashInspector->rig() != damageRig.get()) crashInspector->attachRig(damageRig.get());
        if (crashInspectorPanel->session() != crashInspector.get()) crashInspectorPanel->bindSession(crashInspector.get());
      }
      const bool opening = !crashInspectorPanel->isOpen();
      crashInspectorPanel->setOpen(opening);
      if (crashInspectorBtn) crashInspectorBtn.hidden(opening);
      crashInspectCamReady_ = false;
      if (audio) audio->click("tick");
    }
    return;
  }
  // (watching a tram or bus: nothing is done to the player's own vehicle meanwhile)
  // (v223/b, issue #6 item 3: … but the camera key goes through the camera's modes, as when driving)
  if (watcher && a != "map" && a != "pause" && a != "help" && a != "view") return;
  // 2.4 (lane r): the reality view (key F)
  if (a == "reality") {
    if (state == "reality") closeReality();
    else openReality();
  } else if (a == "health") {
    toggleHealthPanel();
  } else if (a == "pause") {
    if (healthPanel && healthPanel->isOpen()) healthPanel->setOpen(false);
    else if (state == "drive") pause();
    else if (state == "pause") resume();
    else if (state == "edit") leaveEditor("");
    else if (state == "map") closeMap();
    else if (state == "reality") closeReality();  // 2.4 (lane r)
    else if (state == "replay") endReplay();
    else if (state == "theory" && theory) theory->back();
  }
  else if (a == "open" && state == "drive") {
    // on foot beside the vehicle: open or shut what is there (game/openplay.ts)
    // (2.6 lane g: nothing of the vehicle there – the garage door or the thing that opens before the player: game/game_openables.h)
    if (!opens.toggleAt(walker.get())) openablesKey(*this);
  } else if (a == "door" && state == "drive" && def->kind == "pedestrian") {
    footAction();
  } else if (a == "door" && state == "drive" && aircraft) {
    // the flap lever, a notch at a time: 0°, 10°, 20°, 30° – and back up
    flight.flaps = (flight.flaps + 1) % 4;
    audio->click("tick");
  }
  else if (a == "door" && state == "drive" && busService && !walker) {
    // the bus on a line: its doors
    std::vector<BusEvent> ev;
    const BusStopsHere here = busStopsHere();
    busService->toggleDoors(here.front, here.stops, vehicle->speed, ev);
    audio->click("airDoor");
    for (const BusEvent& e : ev) rules->noteAt(e.fault, e.severity, mpos[0], mpos[2], {}, 8);
  }
  else if (a == "door" && state == "drive" && forklift) {
    // the forklift: the operator gets off beside the seat, and on again
    forkliftDoor();
  } else if (a == "door" && state == "drive" && crane && crane->type == "tower") {
    // the tower crane: its operator climbs down, and up again
    towerDoor();
  } else if (a == "door" && state == "drive" && crane && !walker) {
    // the crane: from driving to working it, and back
    craneToggle();
  }
  else if (a == "door" && state == "drive" && showBeside() >= 0) {
    // on the test place on foot beside one of its models: into it (game/showdrive.ts)
    enterShow(showBeside());
  } else if (a == "door" && state == "drive") {
    // (later: out of the tram's cab: the door key gets one in again at its door – after a vehicle went up in flames, a new one – game.ts:3877)
    Parked* parked = walker ? spawnCars->near(walker->x, walker->z) : nullptr;
    if (parked && canEnterParked()) enterParked(*parked);
    // (later: wrecked: newVehicle – game.ts:3880; the aeroplane: boardPlane – game.ts:3881)
    else if (walker) getIn();
    else if (aircraft && !aircraft->onGround()) {
      // (no stepping out in flight by a slip of the finger: the pause menu's "Get out" does that)
      tipText = tr("planeOutMenu", settings.lang);
      tipUntil = time + 4;
    }
    else if (tram) {
      // the tram's doors (auto platform side, re-open during close, speed-locked while moving)
      std::vector<TramEvent>& ev = tramEvents;
      ev.clear();
      tram->toggleDoors(ev);
      if (tram->doorSpeedBlocked) {
        tram->doorSpeedBlocked = false;
        tram->doorInterlockBeepPending = false;
        audio->click("beep");
        hud->message(tr("tramDoorStopFirst", settings.lang));
      }
      noteTram(ev);
    } else getOut();
  }
  else if (a == "view" && state == "replay") {
    ReplayCam& c = replayCam;
    c.mode = c.mode == "behind" ? "driver" : c.mode == "driver" ? "free" : "behind";
    c.yaw = 0;
    c.pitch = c.mode == "driver" ? 0 : -0.25;
  }
  // --- v223/b (issue #6 item 3): watching – the camera key (and the Camera button) go through the game's modes ---
  else if (a == "view" && state == "drive" && watcher) {
    watchView();
  }
  // --- end v223/b ---
  else if (a == "panto" && state == "drive" && tram && !tramAuto) {
    // the tram's pantograph: up to the wire, or down
    std::vector<TramEvent> ev;
    tram->togglePanto(ev);
    audio->click("tick");
    noteTram(ev);
  }
  else if (a == "reverse" && state == "drive" && tram && !walker && !tramAuto) {
    // 3.1.5: toggle tram reverse / shunting direction (BOStrab 25 km/h max; only while standing)
    if (tram->toggleReverseGear()) {
      audio->click("tick");
      hud->message(tr(tram->reverseGear ? "tramReverseOn" : "tramReverseOff", settings.lang));
    } else {
      audio->click("beep");
      hud->message(tr("tramReverseStopFirst", settings.lang));
    }
  }
  else if (a == "view" && state == "drive" && walker) {
    // on foot: through one's own eyes ↔ seen from behind  (later: riding, busRide – game.ts:3904)
    settings.footView = settings.footView == "eyes" ? "behind" : "eyes";
    saveSettings(settings);
    hud->message(tr(settings.footView == "behind" ? "footViewBehind" : "footViewEyes", settings.lang));
  }
  else if (a == "gentle" && state == "drive") {
    // the speed-gentling of the steering on/off (issue #4 item 9): less lock at speed, or the full lock
    settings.speedGentle = !settings.speedGentle;
    saveSettings(settings);
    hud->message(tr(settings.speedGentle ? "speedGentleOn" : "speedGentleOff", settings.lang));
  }
  else if (a == "semiAuto" && state == "drive" && !walker && !aircraft && !tram) {
    // 2.7.0: toggle semi-autopilot driver assist (keeps full autopilot separate)
    settings.semiAutopilot = !settings.semiAutopilot;
    if (semiAuto) semiAuto->reset();
    saveSettings(settings);
    audio->click("tick");
    hud->message(tr(settings.semiAutopilot ? "semiAutoOn" : "semiAutoOff", settings.lang));
  }
  else if (a == "drivetrainToggle" && state == "drive" && effectiveExperimentalModels(settings) && !walker && !aircraft && !tram) {
    // 2.7.0: F4 toggles live 3D engine & gearbox cutaway window on/off (between "always" and "never")
    settings.drivetrainView = (settings.drivetrainView == "always") ? "never" : "always";
    saveSettings(settings);
    audio->click("tick");
    hud->message(tr(settings.drivetrainView == "always" ? "drivetrainAlways" : "drivetrainNever", settings.lang));
  }
  else if (a == "drivetrainMode" && state == "drive" && effectiveExperimentalModels(settings) && !walker && !aircraft && !tram) {
    // 2.7.0: Shift+F4 / F6 cycles live 3D drivetrain cutaway mode: shift -> always -> never -> shift
    settings.drivetrainView = settings.drivetrainView == "shift" ? "always" : settings.drivetrainView == "always" ? "never" : "shift";
    saveSettings(settings);
    audio->click("tick");
    hud->message(tr(settings.drivetrainView == "always" ? "drivetrainAlways" : settings.drivetrainView == "never" ? "drivetrainNever" : "drivetrainShift", settings.lang));
  }
  else if (a == "tarpToggle" && state == "drive" && carTrailer && def && def->trailer && def->model != "truck") {
    // 3.0.0: cycle trailer tarp state: Full -> Partial -> Removed (open flatbed)
    settings.trailerTarp = (settings.trailerTarp + 1) % 3;
    carTrailer->setTarp(settings.trailerTarp);
    saveSettings(settings);
    audio->click("tick");
    const char* key = settings.trailerTarp == 0 ? "tarpFull" : settings.trailerTarp == 1 ? "tarpPartial" : "tarpRemoved";
    hud->message(tr(key, settings.lang));
  }
  else if (a == "slowMo" && state == "drive" && crashTest && crashTest->active) {
    // 3.0.0: cycle Crash-Test slow-motion timescale (1.0x -> 0.25x -> 0.10x)
    const double sc = crashTest->cycleSlowMo();
    audio->click("tick");
    char msg[64];
    std::snprintf(msg, sizeof msg, "Slow-Mo: %.2fx", sc);
    hud->message(msg);
  }
  else if (a == "awdToggle" && state == "drive" && tram && !walker) {
    // 3.1.5: [ key opens/closes left-side tram doors manually
    std::vector<TramEvent>& ev = tramEvents;
    ev.clear();
    tram->toggleDoors(ev, -1);
    if (tram->doorSpeedBlocked) {
      tram->doorSpeedBlocked = false;
      tram->doorInterlockBeepPending = false;
      audio->click("beep");
      hud->message(tr("tramDoorStopFirst", settings.lang));
    }
    noteTram(ev);
  }
  else if (a == "awdToggle" && state == "drive" && vehicle) {
    vehicle->awdActive = !vehicle->awdActive;
    audio->click("tick");
    hud->message(vehicle->awdActive ? "AWD: ON (4x4)" : "AWD: OFF (2WD)");
  }
  else if (a == "diffLock" && state == "drive" && vehicle) {
    vehicle->diffLock = !vehicle->diffLock;
    audio->click("tick");
    hud->message(vehicle->diffLock ? "Diff-Lock: ENGAGED" : "Diff-Lock: OPEN");
  }
  else if (a == "lowRange" && state == "drive" && tram && !walker) {
    // 3.1.5: ] key opens/closes right-side tram doors manually
    std::vector<TramEvent>& ev = tramEvents;
    ev.clear();
    tram->toggleDoors(ev, +1);
    if (tram->doorSpeedBlocked) {
      tram->doorSpeedBlocked = false;
      tram->doorInterlockBeepPending = false;
      audio->click("beep");
      hud->message(tr("tramDoorStopFirst", settings.lang));
    }
    noteTram(ev);
  }
  else if (a == "lowRange" && state == "drive" && vehicle) {
    vehicle->lowRange = !vehicle->lowRange;
    audio->click("tick");
    hud->message(vehicle->lowRange ? "Transfer Case: LOW RANGE" : "Transfer Case: HIGH");
  }
  else if (a == "winchToggle" && state == "drive" && vehicle && offroad && offroad->active) {
    const bool ok = offroad->toggleWinch(*vehicle);
    audio->click("tick");
    if (ok) {
      char msg[112];
      std::snprintf(msg, sizeof msg, "Winch ATTACHED [%s -> %s] (hold Gas to reel)",
                    winchSocketName(offroad->winch.socket), offroad->winch.anchor.kind.c_str());
      hud->message(msg);
    } else {
      hud->message("Winch DETACHED");
    }
  }
  else if (a == "winchCycle" && state == "drive" && vehicle && offroad && offroad->active) {
    const bool ok = offroad->cycleWinchAnchor(*vehicle);
    audio->click("tick");
    if (ok) {
      char msg[112];
      std::snprintf(msg, sizeof msg, "Winch CYCLED [%s -> %s]",
                    winchSocketName(offroad->winch.socket), offroad->winch.anchor.kind.c_str());
      hud->message(msg);
    } else {
      hud->message("No reachable winch anchor");
    }
  }
  else if (a == "tirePressure" && state == "drive" && offroad && offroad->active) {
    const bool low = offroad->toggleTirePressure();
    audio->click("tick");
    hud->message(low ? "CTIS Tire Pressure: LOW 0.9 bar (Mud Air-Down)" : "CTIS Tire Pressure: HIGH 2.4 bar (Trail)");
  }
  else if (a == "view" && state == "drive" && !walker && forklift) {
    // the forklift: from the side → the operator's seat → behind it → the free camera → …
    forklift->nextView();
    forkView();
    if (cameraMode == "free") hud->message(tr("viewFree", settings.lang), tr(inputMode == "touch" ? "freeCamTouch" : "freeCamKeys", settings.lang));
  } else if (a == "view" && state == "drive" && !walker) {
    // the driver's seat → behind the car → the free camera → …
    cameraMode = cameraMode == "cockpit" ? "chase" : cameraMode == "chase" ? "free" : "cockpit";
    input->resetLook(cameraMode == "chase", cameraMode == "free");
    cameraModeChangeCooldown = 0.5;  // (2.2.2) prevent autopilot disengaging on camera mode switch
    if (cameraMode == "free") {
      // it starts where the camera is, and says how it is moved
      fc.ready = false;
      const std::string& lang = settings.lang;
      hud->message(tr("viewFree", lang), tr(inputMode == "touch" ? "freeCamTouch" : "freeCamKeys", lang));
    } else {
      // the next drive begins with the camera the player chose
      settings.view = cameraMode;
      saveSettings(settings);
    }
  } else if (a == "reset" && state == "drive" && !walker) {
    // (in the aeroplane there is no road to be put back on: the key is its autopilot)
    if (aircraft) toggleFlightAuto();
    else resetToRoad();
  } else if (a == "turn") {
    // F3, or "Turn around" in the ⋯ sheet: into the lane of the other direction, or on the spot
    turnAround();
  }
  else if (a == "wiper" && state == "drive" && !walker && !aircraft) {
    // the wiper stalk one place on: off → intermittent → normal → fast
    const WiperMode m = windscreen->cycle();
    audio->click("tick");
    hud->message(tr("wipers.title", settings.lang), tr("wipers." + m, settings.lang));
  }
  else if (a == "service") {
    services->act(state);
  } else if (a == "help") {
    if (state == "drive") {
      state = "pause";
      input->enabled = false;
      hud->showControls([this] { resume(); });
    }
  } else if (a == "map") {
    if (state == "map") closeMap();
    else openMap();
  }
}

/**
 * Back onto the road: into the middle of the lane the car was last driving
 * in, where it touches nothing.  Asked for again from there (something is
 * still in the way): a stretch further on each time.
 */
void Game::repairVehicle() {
  vehicleHealth.repairAll();
  coolingRepairedSinceImpact = false;
  tyresRepairedSinceImpact = false;
  healthModCache = vehicleHealth.modifiers();
  if (damageRig) damageRig->repair();
  // 3.0.0 Pro: repair resets the crash timeline & closes the inspector cleanly
  if (crashInspectorPanel && crashInspectorPanel->isOpen()) crashInspectorPanel->setOpen(false);
  if (crashInspector) {
    if (crashInspector->isInspecting()) crashInspector->exitInspectMode();
    crashInspector->clear();
    if (damageRig) crashInspector->attachRig(damageRig.get());
    crashInspector->startRecording(true);
  }
  if (crashInspectorBtn) crashInspectorBtn.hidden(true);
  crashInspectCamReady_ = false;
  if (offroad && offroad->active) offroad->drainEngineWater();
  if (vehicle) {
    vehicle->healthMod = nullptr;
    vehicle->resetDrivetrain(true);
  }
}

std::string Game::effectiveDamageMode() const {
  return fs::effectiveDamageMode(settings, crashTest && crashTest->active);
}

HealthTelemetry Game::buildHealthTelemetry() const {
  HealthTelemetry t;
  t.health = vehicleHealth;
  t.dirt = services ? services->dirt : 0.0;
  t.manualTransmission = vehicle ? (vehicle->spec.transmission != "automatic") : (settings.transmission != "automatic");
  t.drivingVehicle = (state == "drive") && !walker && !aircraft && !tram && (!def || def->kind != "pedestrian");
  t.damageMode = effectiveDamageMode();
  if (def) t.vehicleName = tr(def->name, settings.lang);
  return t;
}

void Game::openHealth() {
  if (!healthPanel) return;
  if (state == "pause") {
    resume();
    healthPanel->forceRefresh(buildHealthTelemetry());
    healthPanel->setOpen(true);
    return;
  }
  if (healthPanel->isOpen()) {
    healthPanel->setOpen(false);
  } else {
    healthPanel->forceRefresh(buildHealthTelemetry());
    healthPanel->setOpen(true);
  }
}

void Game::toggleHealthPanel() {
  if (!healthPanel) return;
  if (healthPanel->isOpen()) {
    healthPanel->setOpen(false);
    if (audio) audio->click("tick");
    return;
  }
  if (state != "drive" || walker || aircraft || tram || (def && def->kind == "pedestrian")) return;
  healthPanel->forceRefresh(buildHealthTelemetry());
  healthPanel->setOpen(true);
  if (audio) audio->click("tick");
}

void Game::openCrashTest(const CrashTestConfig* asked) {
  if (!crashTest) crashTest = std::make_unique<CrashTestSession>();
  const CrashTestConfig cur = asked ? *asked : crashTest->config;
  const bool running = crashTest->active;
  hud->showCrashTest(
      cur.obstacle, cur.vehicleSpeedKmh, cur.obstacleSpeedKmh, running,
      [this](std::string obstacle, double vehSpd, double obsSpd) {
        // not at once: first what is going to happen, and whether the vehicle stands well for it
        CrashTestConfig cfg;
        cfg.obstacle = std::move(obstacle);
        cfg.vehicleSpeedKmh = vehSpd;
        cfg.obstacleSpeedKmh = obsSpd;
        cfg.timeScale = 1.0;
        const CrashTestPlan plan = crashTestPlan(cfg);
        Hud::CrashTestBrief brief;
        brief.obstacle = cfg.obstacle;
        brief.vehicleMoves = plan.vehicleMoves;
        brief.speedKmh = plan.speedKmh;
        brief.obstacleDist = plan.obstacleDist;
        brief.space = plan.space;
        brief.blockedAt = crashTestBlockedAt(plan);
        hud->showCrashTestConfirm(
            brief, [this, cfg] { startCrashTest(cfg); }, [this] { resume(); }, [this, cfg] { openCrashTest(&cfg); });
      },
      [this] {
        if (crashTest) crashTest->stop();
        repairVehicle();
        resume();
      },
      [this] { hud->showPause(); });
}

double Game::crashTestBlockedAt(const CrashTestPlan& plan) {
  if (!vehicle || !collider) return -1;
  std::array<double, 3> at{};
  vehicle->getModelPosition(at.data());
  const double yaw = vehicle->yaw;
  const double fx = -std::sin(yaw), fz = -std::cos(yaw);
  const double rx = std::cos(yaw), rz = -std::sin(yaw);
  // (the way the ground is needed: ahead, to the left, to the right, behind)
  const double dx = plan.side == 0 ? fx : (plan.side == 1 ? -rx : (plan.side == 2 ? rx : -fx));
  const double dz = plan.side == 0 ? fz : (plan.side == 1 ? -rz : (plan.side == 2 ? rz : -fz));
  // where the vehicle stands now is not asked: it is there already, however near a kerb or a wall
  for (double d = 2.0; d <= plan.space; d += 1.0) {
    const double x = at[0] + dx * d, z = at[2] + dz * d;
    const double gy = groundHeight(x, z);
    if (collider->blocked(x, std::isfinite(gy) ? gy : at[1], z, yaw, 0.1)) return d;
  }
  return -1;
}

void Game::startCrashTest(const CrashTestConfig& cfg) {
  if (!crashTest) crashTest = std::make_unique<CrashTestSession>();
  if (!crashTestWorldAdded && app.scene) {
    app.scene->add(crashTest->root);
    crashTestWorldAdded = true;
  }
  repairVehicle();
  if (crashInspectorPanel && crashInspectorPanel->isOpen()) crashInspectorPanel->setOpen(false);
  if (crashInspector) {
    if (crashInspector->isInspecting()) crashInspector->exitInspectMode();
    crashInspector->clear();
    if (damageRig) crashInspector->attachRig(damageRig.get());
    crashInspector->startRecording(true);
  }
  if (crashInspectorBtn) crashInspectorBtn.hidden(true);
  crashInspectCamReady_ = false;
  double ox = lastGood.x, oy = lastGood.y, oz = lastGood.z, yaw = lastGood.yaw;
  if (vehicle) {
    vehicle->getModelPosition(mpos.data());
    ox = mpos[0];
    oy = mpos[1];
    oz = mpos[2];
    yaw = vehicle->yaw;
  }
  crashTest->setup(ox, oy, oz, yaw, cfg);
  if (vehicle) {
    crashTest->launch(*vehicle);
    input->c.handbrake = 0;
    input->c.gear = 1;
  }
  resume();
}

void Game::openTuning() {
  TuningSpec cur = TuningSpec::parse(settings.tuning);
  if (!settings.emblem.isStock() || !settings.emblem.custom2dName.empty() || !settings.emblem.custom3dName.empty()) {
    cur.emblem = settings.emblem;
  }
  emblem::loadStoredBlobs().detach();
  hud->onUploadEmblem2d = [](Bytes bytes, std::string filename, std::string mime) -> Task<std::string> {
    std::string why;
    const std::string resolved = !mime.empty() ? mime : emblem::detectImageMime(bytes, filename);
    const bool ok = co_await emblem::saveCustom2d(std::move(bytes), resolved, &why);
    co_return ok ? std::string() : (why.empty() ? std::string("Invalid image") : why);
  };
  hud->onUploadEmblem3d = [](Bytes bytes, std::string, std::string) -> Task<std::string> {
    std::string why;
    const bool ok = co_await emblem::saveCustom3d(std::move(bytes), &why);
    co_return ok ? std::string() : (why.empty() ? std::string("Invalid 3D model") : why);
  };
  const double basePs = def ? powerOf(*def, settings.powers) : 130.0;
  hud->showTuning(
      cur, basePs,
      [this, basePs](const TuningSpec& next) {
        settings.tuning = next.serialize();
        settings.emblem = next.emblem;
        saveSettings(settings);
        applyPlayerTuning();
        resume();
        const double ps = vehicle ? peakPowerPs(vehicle->spec) : basePs;
        char msg[96];
        std::snprintf(msg, sizeof msg, "%s · %.0f PS", next.isStock() ? tr("tunStock", settings.lang).c_str() : tr("tuningTitle", settings.lang).c_str(), ps);
        hud->message(msg);
      },
      [this] { hud->showPause(); });
}

void Game::applyPlayerTuning() {
  if (!vehicle || !def || def->model != "car") return;
  TuningSpec ts = TuningSpec::parse(settings.tuning);
  if (!settings.emblem.isStock() || !settings.emblem.custom2dName.empty() || !settings.emblem.custom3dName.empty()) {
    ts.emblem = settings.emblem;
  }
  Vehicle& old = *vehicle;
  old.getModelPosition(mpos.data());
  const double yaw = old.yaw;
  const double odo = old.odometer;
  const bool running = old.engineRunning;
  VehicleSpec base = services->begin(*def, def->spec(arcadeTransmission(settings.arcadeDrive, settings.transmission), powerOf(*def, settings.powers)), !lesson);
  const VehicleSpec tuned = applyTuning(base, ts);
  auto v = std::make_unique<Vehicle>(tuned, driveGround());
  v->awdActive = tuned.awd;
  v->teleport(mpos[0], mpos[1] + 0.04, mpos[2], yaw);
  v->odometer = odo;
  v->resetDrivetrain(running);
  vehicle = std::move(v);
  audio->setVehicle(def->model == "bicycle" ? SoundKind::OnFoot : soundKindOf(def->kind), tuned);
  input->setSteering(tuned.wheelbase, tuned.maxWheelAngle, SteerSpec(tuned));
  if (PlayerCar* pc = playerCar()) {
    if (!tuningKit) tuningKit = std::make_unique<TuningKitRig>();
    tuningKit->apply(pc, ts);
  }
}

Ground& Game::driveGround() {
  if (!activeGround) {
    struct ModeGround : public Ground {
      std::unique_ptr<WorldGround>* world;
      std::unique_ptr<OffroadSession>* off;
      std::unique_ptr<RacingSession>* race;
      void sample(double x, double z, double yRef, GroundSample& out) override {
        if (*off && (*off)->active) { (*off)->terrain.sample(x, z, yRef, out); return; }
        if (*race && (*race)->active) { (*race)->track.sample(x, z, yRef, out); return; }
        if (*world) (*world)->sample(x, z, yRef, out);
      }
    };
    auto mg = std::make_unique<ModeGround>();
    mg->world = &ground;
    mg->off = &offroad;
    mg->race = &racing;
    activeGround = std::move(mg);
  }
  return *activeGround;
}

void Game::stopSpecialModes() {
  if (crashTest && crashTest->active) crashTest->stop();
  if (offroad && offroad->active) {
    offroad->stop();
    if (offroadView) {
      if (offroadRigHost) offroadView->restoreCrewRoot(offroadRigHost->root, offroadRigHost->eye);
      offroadView->detachRig();
      offroadView->clear();
    }
    if (offroadRigHost && offroadRigMesh) {
      offroadRigHost->root->remove(offroadRigMesh);
      for (const ObjectPtr& ch : offroadRigHost->root->children)
        if (ch) ch->visible = true;
    }
    offroadRigMesh.reset();
    offroadRigHost = nullptr;
  }
  if (racing && racing->active) {
    racing->stop();
    if (raceTrackView) raceTrackView->clear();
  }
}

void Game::openOffroad() {
  if (!offroad) offroad = std::make_unique<OffroadSession>();
  const std::string curMap = offroad->terrain.mapId;
  const std::string curRig = offroad->rigId;
  const bool running = offroad->active;
  hud->showOffroad(
      curMap, curRig, running,
      [this](std::string mapId, std::string rigId) {
        stopSpecialModes();
        if (walker) leaveWalk();
        if (demo) endDemo("ended");
        opens.reset(playerCar());
        doorT = -1;
        if (!offroad) offroad = std::make_unique<OffroadSession>();
        if (!offroadView) offroadView = std::make_unique<OffroadRenderer>();
        if (!offroadWorldAdded && app.scene) {
          app.scene->add(offroadView->root);
          offroadWorldAdded = true;
        }
        repairVehicle();
        // Elevate the 192x192 m taiga valley above the world map so city road objects do not poke through
        const double ox = lastGood.x, oz = lastGood.z, oy = lastGood.y + 85.0;
        offroad->start(mapId, rigId, ox, oy, oz);
        offroadView->build(*offroad);
        const OffroadRigDef* rdef = findOffroadRig(rigId);
        const OffroadRigDef& rigDef = rdef ? *rdef : offroadRigs()[0];
        VehicleSpec ospec = rigDef.spec;
        ospec.transmission = arcadeTransmission(settings.arcadeDrive, settings.transmission);
        auto v = std::make_unique<Vehicle>(ospec, driveGround());
        v->awdActive = true;
        v->diffLock = false;
        v->lowRange = false;
        v->teleport(offroad->terrain.spawnX, offroad->terrain.spawnY + 0.15, offroad->terrain.spawnZ, offroad->terrain.spawnYaw);
        v->resetDrivetrain(true);
        vehicle = std::move(v);
        input->setSteering(ospec.wheelbase, ospec.maxWheelAngle, SteerSpec(ospec));
        input->setAutomatic(ospec.transmission == "automatic");
        input->c.handbrake = 0;
        input->c.throttle = 0;
        input->c.brake = 0;
        input->c.steer = 0;
        input->c.clutch = 0;
        input->c.ignition = true;
        input->c.gear = 1;
        spawnHold = false;
        // Isolate the elevated off-road world from ground-level street colliders, traffic and services.
        services->end();
        traffic->clear();
        rail->clear();
        wading->reset();
        rules->placed();
        rules->context.limit = -1;
        rules->context.limitWhen = "";
        rules->context.zone = 0;
        rules->context.urban = false;
        rules->context.roadName = "";
        rules->context.junction = std::nullopt;
        rules->context.onRoad = true;
        rules->context.wrongWay = false;
        // Attach the real Blender GLB off-road vehicle (offroad_4x4 / offroad_6x6 / offroad_8x8) via ExpVehicleRig
        // and completely hide the driving-school CabinCrew (dual controls and instructor are disabled during off-road mode)
        VehicleModel& m = this->model();
        if (!m.cabinCrew()) {
          CabinCrewState offCrew{};
          offCrew.showDriver = true;
          offCrew.driverPresent = true;
          m.updateCrew("offroad", offCrew, 0.0, time, false);
        }
        const std::shared_ptr<Group> crewRoot = m.cabinCrew() ? m.cabinCrew()->root : nullptr;
        offroadView->stashCrewRoot(crewRoot, m.eye);
        if (rigDef.id == "offroad_8x8") m.eye.set(-0.62, 2.42, -2.20);
        else if (rigDef.id == "offroad_6x6") m.eye.set(-0.56, 2.38, -1.60);
        else m.eye.set(-0.44, 1.62, -0.35);

        for (const ObjectPtr& ch : m.root->children)
          if (ch) ch->visible = false;
        const bool allowGlb = !lowGraphics(settings.quality);
        offroadRigMesh = offroadView->attachRig(rigDef, allowGlb);
        m.root->add(offroadRigMesh);
        offroadRigHost = &m;
        resume();
        hud->message(tr("offroadTitle", settings.lang), "[ AWD · ] LOW · F10 DIFF · ; 0.9/2.4b · F9/Shift+F9 WINCH");
      },
      [this] {
        stopSpecialModes();
        applyPlayerTuning();
        resetToRoad();
        resume();
      },
      [this] { hud->showPause(); });
}

void Game::openRacing() {
  if (!racing) racing = std::make_unique<RacingSession>();
  const bool curDrift = (racing->kind == RaceKind::Drift);
  const int curLaps = racing->totalLaps;
  const int curBots = racing->bots.empty() ? 5 : static_cast<int>(racing->bots.size());
  const bool running = racing->active;
  hud->showRacing(
      curDrift, curLaps, curBots, running,
      [this](bool isDrift, int laps, int bots) {
        stopSpecialModes();
        if (walker) leaveWalk();
        if (demo) endDemo("ended");
        opens.reset(playerCar());
        doorT = -1;
        if (!racing) racing = std::make_unique<RacingSession>();
        if (!raceTrackView) raceTrackView = std::make_unique<RaceTrackRenderer>();
        if (!racingWorldAdded && app.scene) {
          app.scene->add(raceTrackView->root);
          racingWorldAdded = true;
        }
        repairVehicle();
        // Place the elevated Nürburgring GP + Nordschleife circuit cleanly above world geometry!
        const double ox = lastGood.x, oz = lastGood.z, oy = lastGood.y + 95.0;
        racing->start(isDrift ? RaceKind::Drift : RaceKind::Circuit, laps, bots, ox, oy, oz);
        raceTrackView->build(*racing);
        // Isolate the elevated circuit from ground-level Baunatal colliders, traffic, rail and services.
        services->end();
        traffic->clear();
        rail->clear();
        wading->reset();
        spawnHold = false;
        rules->placed();
        rules->context.limit = -1;
        rules->context.limitWhen = "";
        rules->context.zone = 0;
        rules->context.urban = false;
        rules->context.roadName = "";
        rules->context.junction = std::nullopt;
        rules->context.onRoad = true;
        rules->context.wrongWay = false;
        if (vehicle) {
          double gx = ox, gy = oy, gz = oz, gyaw = 0.0;
          racing->track.gridPose(static_cast<int>(racing->bots.size()), gx, gy, gz, gyaw);
          vehicle->teleport(gx, gy + 0.08, gz, gyaw);
          vehicle->resetDrivetrain(true);
          input->setAutomatic(vehicle->spec.transmission == "automatic");
          input->c.handbrake = 0;
          input->c.throttle = 0;
          input->c.brake = 0;
          input->c.steer = 0;
          input->c.clutch = 0;
          input->c.ignition = true;
          input->c.gear = 1;
          racing->playerHint = racing->track.project(gx, gz, 0).idx;
        }
        if (online && online->session) {
          online->session->event("race", racing->buildNetEvent("start"));
        }
        resume();
        hud->message(tr("racingTitle", settings.lang), isDrift ? tr("raceDrift", settings.lang) : tr("raceCircuit", settings.lang));
      },
      [this] {
        stopSpecialModes();
        resetToRoad();
        resume();
      },
      [this] { hud->showPause(); });
}

void Game::resetToRoad() {
  Vehicle& v = *vehicle;
  // 3.0.0: KeyT repairs ALL structural & mechanical damage AND places vehicle cleanly back on road (or re-runs Crash-Test / Off-Road / Race!)
  repairVehicle();
  if (offroad && offroad->active) {
    v.teleport(offroad->terrain.spawnX, offroad->terrain.spawnY + 0.15, offroad->terrain.spawnZ, offroad->terrain.spawnYaw);
    v.resetDrivetrain(true);
    spawnHold = false;
    input->setAutomatic(v.spec.transmission == "automatic");
    input->c.handbrake = 0;
    input->c.throttle = 0;
    input->c.brake = 0;
    input->c.steer = 0;
    input->c.clutch = 0;
    input->c.ignition = true;
    input->c.gear = 1;
    wading->reset();
    rules->placed();
    hud->message(tr("vehicleRepaired", settings.lang));
    return;
  }
  if (racing && racing->active) {
    const TrackProjection p = racing->track.project(v.pos[0], v.pos[2], racing->playerHint);
    const TrackSample st = racing->track.atArc(p.s);
    v.teleport(st.x, st.y + 0.08, st.z, std::atan2(-st.tx, -st.tz));
    v.resetDrivetrain(true);
    spawnHold = false;
    input->setAutomatic(v.spec.transmission == "automatic");
    input->c.handbrake = 0;
    input->c.throttle = 0;
    input->c.brake = 0;
    input->c.steer = 0;
    input->c.clutch = 0;
    input->c.ignition = true;
    input->c.gear = 1;
    wading->reset();
    rules->placed();
    racing->playerHint = p.idx;
    hud->message(tr("vehicleRepaired", settings.lang));
    return;
  }
  if (crashTest && crashTest->active) {
    crashTest->setup(lastGood.x, lastGood.y, lastGood.z, lastGood.yaw, crashTest->config);
    crashTest->launch(v);
    input->c.handbrake = 0;
    hud->message(tr("vehicleRepaired", settings.lang));
    return;
  }
  const GoodSpot g = lastGood;
  v.getModelPosition(mpos.data());
  const bool again = time - resetAt.t < 10 && std::hypot(mpos[0] - resetAt.x, mpos[2] - resetAt.z) < 6;
  resetHop = again ? resetHop + 1 : 0;
  const std::optional<Spot> spot = freeSpot(g.x, g.z, g.yaw, resetHop * 15);
  putOnRoad(spot ? *spot : static_cast<const Spot&>(g));
  // (the parking brake on – unless the car drives by itself: then it simply drives on from there)
  // (later: … nor while the lesson is watched, lessonWatch – game.ts:3972)
  if (!(demo && demo->active)) input->c.handbrake = 1;
  hud->message(tr("vehicleRepaired", settings.lang));
}

void Game::putOnRoad(const Spot& spot) {
  Vehicle& v = *vehicle;
  v.teleport(spot.x, spot.y + 0.05, spot.z, spot.yaw);
  if (trailer && trailer->coupled) trailer->coupleBehind(v);
  // (the instructor – and with him the driver of a demonstration drive – forgets where the car was:
  // else the driver would act once more on the lane it has just been taken from)
  rules->placed();
  if (demo && demo->driver) demo->driver->reset();
  // (later: lessonWatch.driver.reset – game.ts:3988)
  lastGood = GoodSpot{{spot.x, spot.y, spot.z, spot.yaw}, time};
  resetAt = ResetAt{spot.x, spot.z, time};
}

/**
 * A place in the middle of a lane where the vehicle touches nothing: the
 * lane nearest to (x, z) that goes the way `yaw` points, at least `ahead`
 * metres on from there – following the route (or the road) over the next
 * junctions if need be.  Null when there is no lane near, or no room.
 */
std::optional<Game::Spot> Game::freeSpot(double x, double z, double yaw, double ahead) {
  World& world = *app.world;
  const double fx = -std::sin(yaw);
  const double fz = -std::cos(yaw);
  Lane* lane = nullptr;
  double at = 0;
  double best = JS_INF;
  world.edgesInBox(x - 15, z - 15, x + 15, z + 15, [&](Edge& e) {
    const LaneGraph::EdgeLanes* el = lanes->edgeLanes[e.id];
    projectOnPolyline(e.pl, x, z, proj);
    for (const std::vector<Lane*>* side : {&el->fwd, &el->back})
      for (Lane* l : *side) {
        if (l->len < 1) continue;
        const double d = std::max(0.0, std::min(l->len, l->dir > 0 ? proj.s - l->s0 : l->s0 - proj.s));
        lanePoint(*l, d, smp);
        // near, going our way, and a road rather than somebody's yard
        const double score = std::hypot(smp.x - x, smp.z - z) + (1 - (smp.tx * fx + smp.tz * fz)) * 6 + (LaneGraph::drivable(e, false) ? 0 : 8);
        if (score < best) {
          best = score;
          lane = l;
          at = d;
        }
      }
  });
  if (!lane || best > 30) return std::nullopt;
  static const std::vector<Connector*> none;
  const std::vector<Connector*>& route = nav->route ? *nav->route : none;
  Lane* cur = lane;
  double d = at + ahead;
  for (double walked = 0, hops = 0; walked < 200 && hops < 14;) {
    if (d > cur->len - 1 && (cur->len > 2.5 || d > cur->len)) {
      // on to the next lane: by the route, else straight on, else by whatever leads on
      Lane* from = cur;
      Connector* c = nullptr;
      for (Connector* r : route)
        if (r->from == from) {
          c = r;
          break;
        }
      if (!c)
        for (Connector* o : from->out)
          if (o->turn == TURN_STRAIGHT) {
            c = o;
            break;
          }
      if (!c)
        for (Connector* o : from->out)
          if (o->turn != TURN_UTURN) {
            c = o;
            break;
          }
      if (!c && !from->out.empty()) c = from->out[0];
      if (!c) return std::nullopt;
      d = std::max(1.5, d - from->len - c->len);
      cur = c->to;
      hops++;
      continue;
    }
    lanePoint(*cur, d, smp);
    const double y = world.surfaceAt(smp.x, smp.z, smp.y + 1.5, hit) ? hit.y : smp.y;
    const double heading = std::atan2(-smp.tx, -smp.tz);
    bool isFree = !collider->blocked(smp.x, y, smp.z, heading, 0.2);
    if (isFree)
      for (const TrafficCar* car : traffic->cars)
        if (std::hypot(car->x - smp.x, car->z - smp.z) < 7) isFree = false;
    if (isFree) return Spot{smp.x, y, smp.z, heading};
    d += 2;
    walked += 2;
  }
  return std::nullopt;
}

// ------------------------------------------------------------- simulation
/** The vehicle driven gets the automatic gearbox, where it has another (for the autopilot, for arcade driving). */
void Game::toAutomatic() {
  if (vehicle->spec.transmission == "automatic") return;
  Vehicle& old = *vehicle;
  old.getModelPosition(mpos.data());
  VehicleSpec spec = def->spec("automatic", powerOf(*def, settings.powers));
  if (def->model == "car" && !settings.tuning.empty()) spec = applyTuning(spec, TuningSpec::parse(settings.tuning));
  std::unique_ptr<Vehicle> v = std::make_unique<Vehicle>(spec, driveGround());
  v->awdActive = spec.awd;
  v->teleport(mpos[0], mpos[1] + 0.02, mpos[2], old.yaw);
  v->odometer = old.odometer;
  vehicle = std::move(v);
  input->setSteering(spec.wheelbase, spec.maxWheelAngle, SteerSpec(spec));
  input->setAutomatic(true);
  hud->gearbox("automatic");
}

/** Arcade driving for the road vehicle driven now (not the tram, the aeroplane, the forklift, a crane at work, nor on foot or watching). */
bool Game::arcadeNow() {
  // (later: … !wrecked – game.ts:4068)
  return settings.arcadeDrive && !watcher && !tram && !aircraft && !forklift && !(crane && crane->operating) && def->kind != "pedestrian" && !walker;
}

void Game::stepOpen(double dt) {
  PlayerCar* c = playerCar();   // (2.6 lane cars: a real car's too)
  const BoardStep r = opens.step(dt, [this](const std::string& k) { audio->click(k); });
  const Boarding* b = opens.board.get();
  if (r.start && b) {
    // the camera goes from where it is to the seat, or to the place beside the door
    doorFrom.pos.copy(app.camera->position);
    doorFrom.quat.copy(app.camera->quaternion);
    if (b->way == "in") {
      leaveWalk();
      opens.setSeat(c, b->seat);
    } else enterWalk();
  }
  // 2.7.0: animate car 6 openings, truck box rear doors, and trailer rear doors/tailgate
  VehicleModel& vm = model();
  BoxBody* boxBody = nullptr;
  PlayerTruck* pt = dynamic_cast<PlayerTruck*>(&vm);
  if (pt) boxBody = pt->body.get();
  else if (auto* pr = dynamic_cast<PlayerRigid*>(&vm)) boxBody = pr->body.get();
  opens.pose(c, boxBody, pt, def && def->trailer && def->model != "truck" ? carTrailer.get() : nullptr);
}

void Game::stepDrive(double dt) {
  // 3.0.0 Pro: Crash Destruction Inspector scrub/playback freezes vehicle physics while inspecting
  if (crashInspector && crashInspector->isInspecting()) {
    acc = 0.0;
    if (crashInspectorPanel) crashInspectorPanel->update(dt);
    return;
  }
  // 3.0.0 Pro: DevTools audio kill-switch transition (simAudio)
  {
    const bool mute = devTools && !devTools->toggles().simAudio;
    if (mute != devAudioMuted_) {
      devAudioMuted_ = mute;
      if (mute) {
        if (soundscape300) soundscape300->silence();
        if (audio) audio->suspend();
      } else if (audio) {
        audio->start();
      }
    }
  }
  static const DevToolsToggles kDefaultDevToggles;
  const DevToolsToggles& devTog = devTools ? devTools->toggles() : kDefaultDevToggles;
  // (arcade driving switched on in the middle of a drive: the automatic gearbox from here on)
  if (arcadeNow()) toAutomatic();
  Vehicle& v = *vehicle;
  Controls& c = input->update(dt, v.speed, v.steerTorque);
  if (debugLook) {
    c.lookYaw = (*debugLook)[0];
    c.lookPitch = (*debugLook)[1];
  }
  if (watcher) {
    stepWatch(dt);
    return;
  }
  if (tram) {
    stepTram(dt);
    return;
  }
  if (def->kind == "pedestrian") {
    stepFoot(dt);
    return;
  }
  if (aircraft) {
    // (later: out of the parked aeroplane, on foot beside it: stepFoot – game.ts:4094)
    stepFlight(dt);
    return;
  }
  if (crane && crane->operating) {
    stepCrane(dt);
    return;
  }
  if (forklift) {
    stepForklift(dt);
    return;
  }
  DriverInput& d = driver;
  d.steer = c.steer;
  d.throttle = c.throttle;
  d.brake = c.brake;
  d.clutch = c.clutch;
  d.handbrake = c.handbrake;
  d.gear = c.gear;
  d.ignition = c.ignition;
  d.starter = c.starter;
  // the free-drive spawn: in gear, no handbrake, held still until the driver
  // gives gas or the brake – the brake holds it (the converter would creep)
  if (spawnHold) {
    if (c.throttle > 0.05 || c.brake > 0.05) spawnHold = false;
    else {
      d.brake = 1;
      d.throttle = 0;
    }
  }
  // a look back over the left shoulder: that is what is asked for before the door is opened
  if (c.lookYaw > 0.9) lookedBackAt = time;
  stepDoor(dt);
  stepOpen(dt);
  if (walker) {
    // nobody in the seat: the vehicle stands as it was left (the keys W S A D walk)
    c.steer = d.steer = parkedSteer;
    c.throttle = d.throttle = 0;
    c.brake = d.brake = 0;
    c.clutch = d.clutch = 0;
    d.starter = false;
    // (not while getting into the car)
    if (!opens.busy()) stepWalk(dt);
  } else opens.idle(c, d, demo && demo->active, parkedSteer);
  // Speed limiter: a key or a pedal on the screen is all or nothing, which makes it hard to hold
  // 30 or 50 km/h.  With the limiter the throttle eases off just below the current limit – the
  // driver still has to brake when the limit drops.
  const double lim = rules ? rules->context.limit : -1;
  if (settings.limiter && lim > 0 && c.gear != -1 && (c.device == "keyboard" || c.device == "touch")) {
    d.throttle = std::min(d.throttle, std::max(0.0, (lim - 0.5 - v.speed * 3.6) / 4));
  }
  // a truck is governed at 90 km/h, a bus at 100, a tractor runs 40 by construction
  const double gov = def->governed;
  if (gov > 0 && v.speed * 3.6 > gov - 5) d.throttle = std::min(d.throttle, std::max(0.0, (gov - 0.5 - v.speed * 3.6) / 4));
  if (demo && demo->active && demo->driver) {
    // Whoever touches a pedal or the steering takes the car over (held for a moment: a wheel
    // that is not quite centred, or a thumb resting on the screen, is no decision).
    const bool hands = (c.throttle > 0.2 || c.brake > 0.2 || std::abs(c.steer) > 0.35 || c.handbrake > 0.5)
                    && cameraModeChangeCooldown <= 0;
    demo->takeT = hands ? demo->takeT + dt : 0;
    if (demo->held) {
      // The assisted autopilot: the player drives for a while – when the hands have been off the
      // controls for a moment, on a road of the network, it drives on to its places from there.
      const bool idle = c.throttle < 0.05 && c.brake < 0.05 && std::abs(c.steer) < 0.1 && c.handbrake < 0.5;
      demo->freeT = idle ? demo->freeT + dt : 0;
      c.gear = 1;
      d.gear = 1;
      if (demo->freeT > 2.5 && currentLane()) {
        demo->held = false;
        demo->takeT = 0;
        demo->stuck = 0;
        // (the way from where the player left it)
        nav->clear();
        hud->message(tr("demoResumed", settings.lang));
      }
    } else if (demo->takeT > 0.18 && settings.autopilotAssist) {
      demo->held = true;
      demo->freeT = 0;
      hud->message(tr("demoHeld", settings.lang));
    } else if (demo->takeT > 0.18) endDemo("taken");
    else {
      v.getModelPosition(mpos.data());
      static const std::vector<Connector*> none;
      const AutoCommand& cmd = demo->driver->step(std::max(dt, 1e-3), v, mpos.data(), nav->route ? *nav->route : none);
      // (until the way is known the car stands: no lane under it yet, or no route found yet)
      const bool ready = nav->busy();
      d.steer = ready ? cmd.steer : 0;
      d.throttle = ready ? cmd.throttle : 0;
      d.brake = ready ? cmd.brake : 0.5;
      d.clutch = 0;
      d.handbrake = 0;
      d.gear = 1;
      d.ignition = true;
      d.starter = !v.engineRunning;
      c.gear = 1;
      c.indicator = cmd.indicator;
      demo->look = cmd.look;
      demo->remark = cmd.remark;
      if (cmd.arrived) {
        d.brake = 1;
        endDemo("arrived");
      }
    }
  }
  // (later: lessonWatch, watching the lesson: the autopilot drives it – game/lessonwatch.ts, game.ts:4199)
  if (autoDrive > 0) {
    // test hook: drive off by itself
    d.ignition = true;
    d.handbrake = 0;
    c.handbrake = 0;
    d.gear = 1;
    c.gear = 1;
    d.throttle = autoDrive;
  }
  // arcade driving: the pedals choose D and R, the vehicle holds at a standstill, the engine runs (game/arcadedrive.ts) –
  // not while the autopilot drives, nor for a passenger
  // (later: … && !lessonWatch – game.ts:4224)
  const bool arcade = arcadeNow() && !(demo && demo->active && !demo->held) && autoDrive <= 0 && !opens.passenger();
  if (arcade) {
    arcadeDrive->step(c.throttle, c.brake, v.speed, dt, d, d.throttle, v.engineRunning);
    c.gear = d.gear;
    c.handbrake = d.handbrake;
    c.ignition = true;
  }

  // 2.7.0: Semi-autopilot assist (obeys user commands while keeping to the road and braking proportionally for curves/overspeed).
  // Runs only when enabled, NOT walking/flying/tram/crane, and NOT under full autopilot control.
  semiAutoBadgeText.clear();
  semiAutoAssisting = false;
  const bool elevatedWorld = (racing && racing->active) || (offroad && offroad->active);
  const bool semiRun = settings.semiAutopilot && semiAuto && !walker && !aircraft && !tram && !crane && !opens.passenger() &&
                       !(demo && demo->active && !demo->held) && autoDrive <= 0 && !rules->yard && !rules->site && !elevatedWorld;
  if (semiRun) {
    v.getModelPosition(mpos.data());
    static const std::vector<Connector*> noneRoute;
    SemiAutoOptions saOpts;
    saOpts.front = def->outline.front;
    saOpts.heavy = def->model == "truck" || def->model == "semi" || def->model == "bus" || def->model == "tractor";
    saOpts.grip = ground ? ground->weatherGrip : 1.0;
    saOpts.indicator = c.indicator;
    saOpts.level = settings.semiAutoLevel;
    saOpts.speedRule = settings.semiAutoSpeedRule;
    saOpts.laneRule = settings.semiAutoLaneRule;
    saOpts.throttleMode = settings.semiAutoThrottle;
    const SemiAutoState& st = semiAuto->step(dt, v, mpos.data(), nav && nav->route ? *nav->route : noneRoute, d, saOpts);
    semiAutoAssisting = st.brakeAssist > 0.02 || std::abs(st.steerAssist) > 0.03 || st.throttleAssist > 0.02;
    semiAutoBadgeText = tr("semiAutoBadge", settings.lang);
    if (st.targetBranch < 0) semiAutoBadgeText += " ↰";
    else if (st.targetBranch > 0) semiAutoBadgeText += " ↱";
    if ((st.brakeAssist > 0.05 || st.reqDecel > 0.85) && std::isfinite(st.safeSpeed) && st.safeSpeed < 50.0) {
      semiAutoBadgeText += " · " + std::to_string(static_cast<int>(std::lround(st.safeSpeed * 3.6))) + " km/h";
    } else if (std::isfinite(st.targetSpeed) && st.targetSpeed < 60.0) {
      semiAutoBadgeText += " · " + std::to_string(static_cast<int>(std::lround(st.targetSpeed * 3.6))) + " km/h";
    }
    if (semiAutoGuide) {
      const bool showGuide = settings.semiAutoPath == "always" ||
                             (settings.semiAutoPath == "active" && (semiAutoAssisting || st.targetBranch != 0 || st.reqDecel > 0.65));
      semiAutoGuide->update(st, showGuide, time, [this](double gx, double gz) { return groundHeight(gx, gz); });
    }
  } else {
    if (semiAuto) semiAuto->reset();
    if (semiAutoGuide) semiAutoGuide->hide();
  }

  services->fuelSim = settings.fuelSim;   // 2.1.3
  if (!elevatedWorld) services->drive(dt, v, d, *def, walker != nullptr, task != nullptr, (demo && demo->active) || autoDrive > 0);
  // through water: washed, the brakes wet (weaker while the physics steps), the engine drowned, the spray (game/wading.ts)
  // Not during the elevated Nürburgring / Off-Road worlds: world water tiles sit metres below them.
  WadingTip wadeTip;
  if (!elevatedWorld) {
    wadeTip = wading->step(dt, walker || tram || aircraft ? nullptr : &v, def->model, services->dirt, d.brake, !lowGraphics(settings.quality), app.sky.hemi->intensity / 1.2);
  }
  if (!wadeTip.empty()) {
    tipText = tr(wadeTip, settings.lang);
    tipUntil = time + 6;
  }
  const double pedal = d.brake;
  // (wet brakes are road physics too: not when it is switched off)
  if (!settings.evenRoads && !elevatedWorld) d.brake *= wading->brakeFactor();
  // 3.0.0: Crash-Test slow-motion timescale & soft-body destruction + component health hooks
  const double simScale = ((crashTest && crashTest->active) ? crashTest->config.timeScale : 1.0) * (devTog.timeScale != 1.0 ? devTog.timeScale : 1.0);
  const double effDt = dt * simScale;
  if (!damageRig) damageRig = std::make_unique<VehicleDamageRig>();
  if (!damageWorldAdded && app.scene) {
    app.scene->add(damageRig->worldGroup);
    damageWorldAdded = true;
  }
  VehicleModel& curModel = this->model();
  if (damageAttachedTo != &curModel && !aircraft && !tram && def->model != "motorcycle" && def->model != "bicycle" && def->kind != "pedestrian") {
    const bool wasAttached = damageAttachedTo != nullptr;
    damageAttachedTo = &curModel;
    damageRig->attachTo(&curModel, v.spec.length.value_or(4.65), v.spec.width.value_or(1.76), def->model == "car" ? 1.46 : 2.6);
    if (crashInspector) {
      if (wasAttached) {
        if (crashInspectorPanel && crashInspectorPanel->isOpen()) crashInspectorPanel->setOpen(false);
        if (crashInspector->isInspecting()) crashInspector->exitInspectMode();
        crashInspector->clear();
        crashInspector->startRecording(true);
      }
      crashInspector->attachRig(damageRig.get());
    }
  }
  const std::string dmgMode = effectiveDamageMode();
  const bool wearActive = (dmgMode != "off");
  const bool jbeamActive = (dmgMode == "realistic") && devTog.simJBeam;
  const bool applyHealth = wearActive && !aircraft && !tram && def->model != "bicycle" && def->kind != "pedestrian" && !settings.arcadeDrive;
  healthModCache = vehicleHealth.modifiers();
  v.healthMod = applyHealth ? &healthModCache : nullptr;
  // A hit that the scenery collider does not know of (another vehicle, a tram): where the body was touched – the
  // point of its outline nearest to (towardX, towardZ), or without such a place the one the push (nx, nz) comes
  // from – and how fast the two closed.
  const auto softBodyHit = [&](double nx, double nz, double closing, const double* towardX, const double* towardZ) {
    if (!jbeamActive || !damageRig || aircraft || tram || def->kind == "pedestrian" || closing < 2.2) return;
    const double vLen = v.spec.length.value_or(4.65);
    const double vWid = v.spec.width.value_or(1.76);
    const double hl = vLen * 0.5, hw = vWid * 0.5;
    const Quaternion qCar(v.quat[0], v.quat[1], v.quat[2], v.quat[3]);
    const Quaternion invQ = qCar.clone().conjugate();
    v.getModelPosition(mpos.data());
    const Vector3 carPos(mpos[0], mpos[1], mpos[2]);
    Vector3 ln(nx, 0.0, nz);
    ln.applyQuaternion(invQ);
    ln.y = 0.0;
    if (ln.lengthSq() < 1e-8) return;
    ln.normalize();
    Vector3 lp;
    if (towardX && towardZ) {
      lp.set(*towardX - carPos.x, 0.0, *towardZ - carPos.z);
      lp.applyQuaternion(invQ);
      lp.x = std::clamp(lp.x, -hw, hw);
      lp.z = std::clamp(lp.z, -hl, hl);
    } else {
      const double reach = 1.0 / std::max(std::abs(ln.x) / hw, std::abs(ln.z) / hl);
      lp.set(-ln.x * reach, 0.0, -ln.z * reach);
    }
    const LocalImpact li{.lx = lp.x, .ly = 0.55, .lz = lp.z, .nx = ln.x, .ny = 0.0, .nz = ln.z, .speed = closing,
                         .impulse = v.spec.mass * closing, .pole = false, .roof = false, .contactWidth = 0.85};
    int paintHex = 0xf4f4f0;
    if (const auto* pc = dynamic_cast<const PlayerCar*>(&curModel)) paintHex = pc->exterior.paint->color.getHex();
    coolingRepairedSinceImpact = false;
    tyresRepairedSinceImpact = false;
    vehicleHealth.applyImpact(li, vLen, vWid, def->model == "car" ? 1.46 : 2.6);
    damageRig->onImpact(li, vehicleHealth, carPos, qCar, Vector3(v.vel[0], v.vel[1], v.vel[2]), paintHex);
    if (crashInspector && !crashInspector->isInspecting()) {
      if (crashInspector->rig() != damageRig.get()) crashInspector->attachRig(damageRig.get());
      crashInspector->notifyImpact(li);
    }
  };

  bool runPhysics = devTog.simVehiclePhysics;
  if (!runPhysics) {
    acc = 0.0;
    if (devTools && devTools->consumeSingleStep()) {
      runPhysics = true;
      acc = 1.0 / 60.0;
    }
  }
  if (runPhysics && devTog.simVehiclePhysics) acc = std::min(acc + effDt, 0.1);
  bool stalled = false;
  bool grind = false;
  std::vector<CollisionHit> frameHits;
  std::vector<LocalImpact> localHits;
  std::vector<pe::physics::DestructibleAudioEvent> destructibleAudio;
  // (later: a vehicle that went up in flames is not there any more, wrecked – game.ts:4246)
  if (runPhysics && flyHold()) acc = 0;
  while (runPhysics && acc >= PHYS_DT) {
    v.step(PHYS_DT, d);
    if (trailer && !elevatedWorld) trailer->step(PHYS_DT, v, d);
    // (the semi-trailer swung round against the tractor's cab)
    if (!elevatedWorld) {
      if (const auto* semi = dynamic_cast<const SemiTrailer*>(trailer.get()); semi && semi->jackknifeEvent) rules->note("semiJackknife", "major");
    }
    acc -= PHYS_DT;
    if (v.stalledEvent) stalled = true;
    if (v.gearGrind) grind = true;
    frameHits.clear();
    // Ground-level world scenery colliders (buildings / parked cars with height-unbounded footprints)
    // must never project invisible walls through the elevated Nürburgring or Off-Road worlds.
    if (!elevatedWorld) {
      const double hitSpeed = collider->resolve(v, &frameHits);
      if (hitSpeed > impact) impact = hitSpeed;
      // 3.2.0 (PE 0.3.0): Coupled 3D elastoplastic roadside infrastructure destruction (signs, lamps, bollards, Ampels, trees)
      if (jbeamActive && destructibles && !aircraft && !tram && def->kind != "pedestrian") {
        const Quaternion qCar(v.quat[0], v.quat[1], v.quat[2], v.quat[3]);
        v.getModelPosition(mpos.data());
        const Vector3 carOrigin(mpos[0], mpos[1], mpos[2]);
        const double vLen = v.spec.length.value_or(4.65);
        const double vWid = v.spec.width.value_or(1.76);
        const double vHgt = def->model == "car" ? 1.46 : 2.6;
        const bool isBusVeh = (def->kind == "bus" || def->model == "bus" || vLen > 7.5);
        const double dHit = destructibles->step(
            PHYS_DT, v, carOrigin, qCar, vWid, vLen, vHgt, isBusVeh, &localHits, &destructibleAudio,
            [this](const DestructibleWorldSystem::ObjectMeta& meta) {
              if (meta.propKind == "sign") {
                if (signs) signs->hidePostNear(meta.tileKey, meta.x, meta.z);
              } else if (meta.propKind == "signal") {
                if (signalHeads) signalHeads->hidePoleNear(meta.x, meta.z);
              } else if (meta.propKind == "pedlight") {
                if (pedHeads) pedHeads->hidePoleNear(meta.x, meta.z);
              } else if (props) {
                props->hidePropNear(meta.tileKey, meta.x, meta.z, meta.propKind);
              }
            });
        if (dHit > impact) impact = dHit;
      }
    }
    // Convert world-space scenery contacts into vehicle-local soft-body impacts
    if (!elevatedWorld && !frameHits.empty() && !aircraft && !tram) {
      const Quaternion qCar(v.quat[0], v.quat[1], v.quat[2], v.quat[3]);
      const Quaternion invQ = qCar.clone().conjugate();
      v.getModelPosition(mpos.data());
      const Vector3 carOrigin(mpos[0], mpos[1], mpos[2]);
      for (const CollisionHit& ch : frameHits) {
        if (ch.speed < 2.2) continue;
        Vector3 lp(ch.wx - carOrigin.x, ch.wy - carOrigin.y, ch.wz - carOrigin.z);
        lp.applyQuaternion(invQ);
        Vector3 ln(ch.nx, ch.ny, ch.nz);
        ln.applyQuaternion(invQ);
        localHits.push_back(LocalImpact{.lx = lp.x, .ly = std::max(0.25, lp.y), .lz = lp.z, .nx = ln.x, .ny = ln.y, .nz = ln.z, .speed = ch.speed, .impulse = ch.impulse, .pole = ch.pole, .roof = false});
      }
    }
    // Rollover roof/pillar impact detection (asymmetric side bias from roll angle)
    if (v.lastBodyImpact > 2.6 && v.upright < 0.35) {
      const double roofSide = (v.angVel[2] >= 0.0) ? -0.58 : 0.58;
      localHits.push_back(LocalImpact{.lx = roofSide, .ly = 1.44, .lz = 0.05, .nx = 0.0, .ny = -1.0, .nz = 0.0,
                                      .speed = v.lastBodyImpact, .impulse = v.spec.mass * v.lastBodyImpact * 0.5,
                                      .pole = false, .roof = true, .geometry = ImpactGeometry::RolloverRoof});
      if (v.lastBodyImpact > impact) impact = v.lastBodyImpact;
    }
    // Crash-test physics: concrete wall / oncoming car / launch ramp / water-barrel burst
    if (crashTest && crashTest->active) {
      std::vector<Vector3> spillPts;
      auto ctHits = crashTest->step(v, PHYS_DT, &spillPts);
      for (LocalImpact& li : ctHits) {
        if (li.speed > impact) impact = li.speed;
        localHits.push_back(li);
      }
      // Spawn glossy organic fluid puddles & splash droplets when crash-test barrels rupture
      if (!spillPts.empty()) {
        for (size_t si = 0; si < spillPts.size(); si++) {
          const Vector3& pt = spillPts[si];
          const double gy = groundHeight(pt.x, pt.z);
          const double py = std::isfinite(gy) ? gy : pt.y;
          const double rad = 0.72 + static_cast<double>(si % 3) * 0.22;
          const int fluidHex = (si % 2 == 0) ? 0x1c7cc0 : 0x1e8c58;
          if (jbeamActive && damageRig) {
            damageRig->addFluidSpill(pt, fluidHex, rad, py);
          }
        }
      }
    }
    // 3.0.0 (Pillars 8 & 9): Off-Road deformable rut terrain / winch & Nürburgring racing / drift physics
    if (offroad && offroad->active) {
      std::vector<OffroadSprayEvent> spray;
      const bool pulling = d.throttle > 0.15;
      const bool wasHydro = offroad->hydroLocked;
      offroad->step(v, pulling, PHYS_DT, &spray);
      if (offroad->winch.lastSnapUprooted) {
        if (soundscape300) soundscape300->playIceCrack(0.75);
        hud->message("Sapling UPROOTED! Re-attach winch to a sturdier tree");
      }
      if (!wasHydro && offroad->hydroLocked) {
        if (soundscape300) soundscape300->playImpact(4.5, false, true);
        hud->message("HYDRO-LOCK! Snorkel submerged — press T to recover");
      }
      if (!offroad->lastStageMessage.empty()) {
        audio->click("tick");
        hud->message(offroad->lastStageMessage);
      }
      if (offroadView) offroadView->update(*offroad, v, spray, PHYS_DT, time);
    }
    if (racing && racing->active) {
      racing->step(v, PHYS_DT, impact > 2.5);
      if (raceTrackView) raceTrackView->update(*racing, v, PHYS_DT, time);
    }
  }
  // Synchronize the live Blender GLB off-road vehicle (4x4/6x6/8x8 wheels, steering, lighting) and hide driving-school CabinCrew
  if (offroad && offroad->active && offroadView) {
    const OffroadRigDef* rdef = findOffroadRig(offroad->rigId);
    const OffroadRigDef& rigDef = rdef ? *rdef : offroadRigs()[0];
    const bool allowGlb = !lowGraphics(settings.quality);
    const bool blinkPhase = static_cast<long long>(std::floor(time * 3.0)) % 2 == 0;
    const bool blinkL = blinkPhase && (c.indicator == -1 || c.hazard);
    const bool blinkR = blinkPhase && (c.indicator == 1 || c.hazard);
    offroadView->syncRig(rigDef, v, allowGlb, pedal > 0.03, v.gear == -1, c.lowBeam, c.highBeam, blinkL, blinkR);
    if (offroadRigHost && offroadRigMesh) {
      if (const CabinCrew* cc = offroadRigHost->cabinCrew(); cc && cc->root && cc->root->parent == offroadRigHost->root.get()) {
        offroadView->stashCrewRoot(cc->root, offroadRigHost->eye);
      }
      for (const ObjectPtr& ch : offroadRigHost->root->children) {
        if (ch && ch != offroadRigMesh) ch->visible = false;
      }
    }
  }
  // 3.2.0 (PE 0.3.0): Refresh pooled 3D destructible meshes (0 draw calls while intact) & trigger spatial foley audio
  if (destructibles && !elevatedWorld) {
    v.getModelPosition(mpos.data());
    const Vector3 dAnchor(mpos[0], mpos[1], mpos[2]);
    destructibles->syncMeshes(dAnchor);
    if (soundscape300 && !destructibleAudio.empty()) {
      const Quaternion qCar(v.quat[0], v.quat[1], v.quat[2], v.quat[3]);
      Vector3 right(1.0, 0.0, 0.0);
      right.applyQuaternion(qCar);
      const size_t cap = std::min<size_t>(destructibleAudio.size(), 4u);
      for (size_t i = 0; i < cap; ++i) {
        const auto& ev = destructibleAudio[i];
        const double dx = ev.wx - dAnchor.x;
        const double dz = ev.wz - dAnchor.z;
        const double dist = std::max(1.0, std::hypot(dx, dz));
        const double panX = std::clamp((dx * right.x + dz * right.z) / dist, -1.0, 1.0);
        const double inten = std::clamp(ev.intensity_01, 0.15, 1.0);
        if (ev.kind == pe::physics::AudioEventKind::WoodCrackBranchDrop) {
          soundscape300->playIceCrack(std::clamp(inten * 0.95, 0.35, 1.0));
          soundscape300->playImpact(5.5 + inten * 8.5, false, false, panX);
        } else if (ev.kind == pe::physics::AudioEventKind::GlassShatter ||
                   ev.kind == pe::physics::AudioEventKind::WindshieldSpiderweb) {
          soundscape300->playImpact(6.5 + inten * 12.0, true, false, panX);
        } else {
          soundscape300->playImpact(3.8 + inten * 15.0, false, false, panX);
        }
      }
    }
  }
  // Apply localized mechanical & visual soft-body destruction + step thermal/wear/debris sim
  // governed by effectiveDamageMode(): 'off' (none), 'wear' (component wear & thermal only), 'realistic' (full JBeam).
  if (!aircraft && !tram && def->kind != "pedestrian" && wearActive) {
    const double vLen = v.spec.length.value_or(4.65);
    const double vWid = v.spec.width.value_or(1.76);
    const double vHgt = def->model == "car" ? 1.46 : 2.6;
    v.getModelPosition(mpos.data());
    const Vector3 carPos(mpos[0], mpos[1], mpos[2]);
    const Quaternion carQuat(v.quat[0], v.quat[1], v.quat[2], v.quat[3]);
    const Vector3 carVel(v.vel[0], v.vel[1], v.vel[2]);
    int paintHex = 0xf4f4f0;
    if (const auto* pc = dynamic_cast<const PlayerCar*>(&curModel)) paintHex = pc->exterior.paint->color.getHex();
    if (jbeamActive) {
      for (const LocalImpact& li : localHits) {
        coolingRepairedSinceImpact = false;
        tyresRepairedSinceImpact = false;
        vehicleHealth.applyImpact(li, vLen, vWid, vHgt);
        if (damageRig) damageRig->onImpact(li, vehicleHealth, carPos, carQuat, carVel, paintHex);
        if (crashInspector && !crashInspector->isInspecting()) {
          if (crashInspector->rig() != damageRig.get()) crashInspector->attachRig(damageRig.get());
          crashInspector->notifyImpact(li);
        }
      }
    }
    vehicleHealth.step(v, pedal, d.throttle, effDt);
    if (jbeamActive && damageRig) {
      damageRig->step(vehicleHealth, carPos, carQuat, effDt, time, [this](double gx, double gz) { return groundHeight(gx, gz); });
      // 3.2.0 (PE 0.3.0): Trigger spatial laminated-spiderweb / tempered-ESG shatter audio cues
      if (soundscape300) {
        const auto glassEvents = damageRig->consumeGlassAudio();
        const size_t gCap = std::min<size_t>(glassEvents.size(), 3u);
        for (size_t gi = 0; gi < gCap; ++gi) {
          const auto& gev = glassEvents[gi];
          const double panX = std::clamp(gev.wx / std::max(0.5, vWid * 0.5), -1.0, 1.0);
          const double inten = std::clamp(gev.intensity_01, 0.25, 1.0);
          if (gev.kind == pe::physics::GlassAudioKind::WindshieldSpiderweb ||
              gev.kind == pe::physics::GlassAudioKind::PvbMembraneTear) {
            soundscape300->playIceCrack(std::clamp(inten * 0.9, 0.35, 1.0));
          }
          soundscape300->playImpact(7.5 + inten * 12.0, true, false, panX);
        }
      }
      const double keepRad = vehicleHealth.radiatorHealth;
      const double keepFan = vehicleHealth.fanHealth;
      const double keepPan = vehicleHealth.oilPanHealth;
      const bool keepCoolLeak = vehicleHealth.fluidLeakCoolant;
      const bool keepOilLeak = vehicleHealth.fluidLeakOil;
      const auto keepBlown = vehicleHealth.tyreBlown;
      const auto keepDetached = vehicleHealth.wheelDetached;
      damageRig->syncToHealth(vehicleHealth);
      if (coolingRepairedSinceImpact) {
        vehicleHealth.radiatorHealth = keepRad;
        vehicleHealth.fanHealth = keepFan;
        vehicleHealth.oilPanHealth = keepPan;
        vehicleHealth.fluidLeakCoolant = keepCoolLeak;
        vehicleHealth.fluidLeakOil = keepOilLeak;
      }
      if (tyresRepairedSinceImpact) {
        vehicleHealth.tyreBlown = keepBlown;
        vehicleHealth.wheelDetached = keepDetached;
      }
    }
  }
  d.brake = pedal;
  if (!elevatedWorld && countUniqueStreets) path->add(v.pos[0], v.pos[2]);
  // 3.0.0 Pro: record frame-by-frame crash timeline while JBeam is active
  if (jbeamActive && damageRig && crashInspector) {
    if (crashInspector->rig() != damageRig.get()) crashInspector->attachRig(damageRig.get());
    if (!crashInspector->isInspecting()) {
      v.getModelPosition(mpos.data());
      CrashInspectorRecordInput in;
      in.rig = damageRig.get();
      in.health = &vehicleHealth;
      in.carPos = Vector3(mpos[0], mpos[1], mpos[2]);
      in.carQuat = Quaternion(v.quat[0], v.quat[1], v.quat[2], v.quat[3]);
      in.carVel = Vector3(v.vel[0], v.vel[1], v.vel[2]);
      in.dtSec = dt;
      in.impactG = -1.0;
      in.explicitTimeSec = -1.0;
      in.localImpact = nullptr;
      crashInspector->record(in);
    }
  }
  // a refused gear change: crunch, then the lever springs back
  if (grind) {
    if (grindT <= 0) audio->click("grind");
    grindT += dt;
    if (grindT > 0.35) {
      c.gear = v.gear;
      grindT = 0;
    }
    tipText = tr("pressClutch", settings.lang);
    tipUntil = time + 2.5;
  } else grindT = 0;

  v.getModelPosition(mpos.data());
  // (the traffic wants the middle of the vehicle's length; a truck is measured from the middle of its wheelbase)
  const double mid = (def->outline.rear - def->outline.front) / 2;
  PlayerState car;
  car.x = mpos[0] + std::sin(v.yaw) * mid;
  car.y = mpos[1];
  car.z = mpos[2] + std::cos(v.yaw) * mid;
  car.yaw = v.yaw;
  car.speed = v.speed;
  car.length = v.spec.length.value_or(4.28);
  car.width = v.spec.width.value_or(1.79);
  // (somebody who walked away from the vehicle: the traffic comes and goes round them, and the parked vehicle is in its way)
  const bool away = !elevatedWorld && walkerAway();
  const OnFoot* wk = elevatedWorld ? nullptr : walker.get();
  PlayerState walkerState;
  if (away && wk) {
    walkerState.x = wk->x;
    walkerState.y = wk->y;
    walkerState.z = wk->z;
    walkerState.yaw = wk->yaw;
    walkerState.speed = wk->speed;
    walkerState.length = 0.6;
    walkerState.width = 0.6;
    walkerState.onFoot = true;
  }
  PlayerState& player = away && wk ? walkerState : car;
  // (the lane the vehicle was on in the last step, and where its middle was along it: the cyclists are sent along by it)
  player.lane = rules->context.onRoad ? currentLane() : nullptr;
  player.s = laneFront() - player.length / 2;
  player.horn = c.horn && !away;
  if (elevatedWorld) {
    // The elevated Nürburgring / Off-Road worlds are completely isolated from ground-level
    // traffic, pedestrians, cyclists, trams and rail obstacles (several of them only check XZ).
    railBoxes.clear();
    traffic->obstacles.clear();
  } else {
    signals->setWorldClock(gameNow(), plat::timezoneOffsetMin(gameNow()));
    if (devTog.simSignals) signals->update(dt);
    // trams and trains: they keep clear of the cars, the cars of them
    railTrace("drive: rails");  // (2.4, lane t)
    if (devTog.simRail) stepRail(dt, player, true);
    railTrace("drive: rails stepped");
    std::vector<PlayerState>& boxes = railBoxes;
    boxes.clear();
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
        boxes.push_back(b);
      }
    }
    if (trailer) {
      // the trailer is in the way of the traffic like the truck itself
      const Trailer& t = *trailer;
      {
        const std::optional<TrailerOutline> o = trailerOf(*def).value_or(TrailerOutline{TRAILER_OUTLINE.front, TRAILER_OUTLINE.rear, TRAILER_OUTLINE.hw, TRAILER_OUTLINE.hitch});
        const double off = (o->front - o->rear) / 2;
        PlayerState b;
        b.x = t.x - std::sin(t.yaw) * off;
        b.y = t.y;
        b.z = t.z - std::cos(t.yaw) * off;
        b.yaw = t.yaw;
        b.speed = t.coupled ? t.speed : 0;
        b.length = o->front + o->rear;
        b.width = o->hw * 2;
        b.own = t.coupled;
        b.parked = !t.coupled;
        boxes.push_back(b);
      }
    }
    if (walker && !away) {
      PlayerState b;
      b.x = walker->x;
      b.y = walker->y;
      b.z = walker->z;
      b.yaw = walker->yaw;
      b.speed = 0;
      b.length = 0.6;
      b.width = 0.6;
      boxes.push_back(b);
    }
    // (later: !wrecked – game.ts:4311)
    if (away) {
      PlayerState b;
      b.x = car.x;
      b.y = car.y;
      b.z = car.z;
      b.yaw = car.yaw;
      b.speed = 0;
      b.length = car.length;
      b.width = car.width;
      b.parked = true;
      boxes.push_back(b);
    }
    // (the other players' vehicles, when playing together: the traffic keeps clear of them too – lane m)
    if (online) online->obstacles(boxes);
    traffic->obstacles.clear();
    for (PlayerState& b : boxes) traffic->obstacles.push_back(&b);
    // (the horn: the people on foot near it start)
    railTrace("drive: traffic");
    if (devTog.simTraffic) {
      if (!devTog.simPedestrians && traffic) {
        // 3.0.0 Pro: pedestrian AI kill-switch - snapshot walkers by id, advance traffic, restore frozen walkers.
        struct PedSnap {
          double x = 0, y = 0, z = 0, yaw = 0, phase = -1, waited = 0, speed = 0;
          std::string state;
        };
        std::unordered_map<int, PedSnap> snaps;
        for (Pedestrian* p : traffic->peds())
          if (p) snaps[p->id] = PedSnap{p->x, p->y, p->z, p->yaw, p->phase, p->waited, p->speed, p->state};
        traffic->update(dt, player);
        for (Pedestrian* p : traffic->peds())
          if (p) {
            const auto it = snaps.find(p->id);
            if (it != snaps.end()) {
              p->x = it->second.x;
              p->y = it->second.y;
              p->z = it->second.z;
              p->yaw = it->second.yaw;
              p->phase = it->second.phase;
              p->waited = it->second.waited;
              p->speed = it->second.speed;
              p->state = it->second.state;
            }
          }
      } else {
        traffic->update(dt, player);
      }
    } else if (traffic) {
      traffic->events.clear();
    }
    railTrace("drive: traffic stepped");
    // run into a tram (or hit by one): pushed clear – it does not give way
    if (const std::optional<RailTraffic::Touch> tram = rail->touching(RailPlayer{player.x, player.y, player.z, player.yaw, player.length, player.width})) {
      v.translate(tram->nx * std::min(0.4, tram->depth + 0.02), 0, tram->nz * std::min(0.4, tram->depth + 0.02));
      const double closing = (v.vel[0] - tram->vx) * tram->nx + (v.vel[2] - tram->vz) * tram->nz;
      if (closing < 0) {
        v.applyImpulse(v.pos[0], v.pos[1], v.pos[2], -tram->nx * closing * v.spec.mass * 1.15, 0, -tram->nz * closing * v.spec.mass * 1.15);
        impact = std::max(impact, -closing);
        if (!away) softBodyHit(tram->nx, tram->nz, -closing, nullptr, nullptr);
      }
    }
    // (a car of the traffic that ran into the player: it stands still by the time its contact is told – what it
    // brought is in the collision told just before)
    const TrafficCar* struckBy = nullptr;
    double struckSpeed = 0;
    for (const TrafficEvent& ev : traffic->events) {
      if (ev.type == "collision") {
        struckBy = ev.car;
        struckSpeed = std::max(0.0, ev.speed - std::abs(player.speed));
        if (soundscape300) soundscape300->playImpact(std::max(8.0, std::abs(v.speed)), vehicleHealth.windscreenCrack > 0.05, vehicleHealth.fluidLeakCoolant);
        audio->click("crash");
      } else if (ev.type == "contact") {
        // out of the other vehicle by the shortest way, and no more speed into it (a little bounce): it is solid
        v.translate(ev.nx * (ev.depth + 0.02), 0, ev.nz * (ev.depth + 0.02));
        const double vn = v.vel[0] * ev.nx + v.vel[2] * ev.nz;
        // the bodywork takes it as well: dented where the other vehicle is
        if (ev.car && !ev.ped && !away) {
          const double closing = std::max(-vn, ev.car == struckBy ? struckSpeed * 0.8 : 0.0);
          const EasedPose* at = ev.car->drawn ? &*ev.car->drawn : nullptr;
          const double ox = at ? at->x : ev.car->x, oz = at ? at->z : ev.car->z;
          softBodyHit(ev.nx, ev.nz, closing, &ox, &oz);
        }
        if (vn < 0) v.applyImpulse(v.pos[0], v.pos[1], v.pos[2], -ev.nx * vn * v.spec.mass * 1.2, 0, -ev.nz * vn * v.spec.mass * 1.2);
        // (somebody on foot run into: a thud – 2.1.2)
        if (ev.ped && ev.speed > 1.2) audio->click("bump");
      } else if (ev.type == "cyclistEndangered" && ev.hit) audio->click("bump");
    }
  }
  // on its side or roof: that is the end of this drive – count it as a crash and start again on the road
  if (v.upright < 0.35) {
    rolledT += dt;
    if (rolledT > 2.2 && std::abs(v.speed) < 5) {
      rolledT = 0;
      impact = std::max(impact, 12.0);
      resetToRoad();
      tipText = tr("rolledOver", settings.lang);
      tipUntil = time + 6;
    }
  } else rolledT = 0;
  const double impactNow = impact;
  if (impactNow > 1.2) {
    if (soundscape300) soundscape300->playImpact(impactNow, vehicleHealth.windscreenCrack > 0.05, vehicleHealth.fluidLeakCoolant);
    audio->click(impactNow > 4 ? "crash" : "bump");
  }
  impact = 0;

  PlayerSnapshot snap;
  snap.x = player.x;
  snap.y = player.y;
  snap.z = player.z;
  snap.yaw = v.yaw;
  snap.speed = v.speed;
  snap.indicator = c.indicator;
  snap.hazard = c.hazard;
  // (on a demonstration drive it is the driver who looks over the shoulder)
  snap.lookYaw = demo && demo->active ? demo->look : c.lookYaw;
  snap.seatbelt = c.seatbelt;
  // (arcade driving: no handbrake to forget, no engine to stall – nothing of it judged)
  snap.handbrake = arcade ? 0 : c.handbrake;
  snap.stalled = stalled && !arcade;
  snap.hitScenery = impactNow;
  snap.length = v.spec.length.value_or(4.28);
  snap.front = def->outline.front;
  snap.lowBeam = c.lowBeam;
  {
    const WeatherState& wnNow = weatherNow();
    snap.isWet = wnNow.wet > 0.25 || rainIntensity(wnNow) > 0.15;
    const DateFields df = plat::localFields(gameClock.ms());
    snap.localHour = df.hours + df.minutes / 60.0;
  }
  // (a passenger does not drive: nothing to judge)
  // During the elevated Nürburgring / Off-Road worlds the world road network lies ~95 m below:
  // do not let RuleMonitor judge world roads, impose a 50 km/h town limit or fire StVO faults.
  if (elevatedWorld) {
    rules->context.limit = -1;
    rules->context.limitWhen = "";
    rules->context.zone = 0;
    rules->context.urban = false;
    rules->context.roadName = "";
    rules->context.junction = std::nullopt;
    rules->context.onRoad = true;
    rules->context.wrongWay = false;
  } else if (!opens.passenger()) {
    if (devTog.simRules) rules->update(dt, snap, traffic->events);
  }
  if (devTog.simRules) signalTips(dt);
  // blue lights and siren near by: what to do (src/sim/emergency) – not judged on a demonstration drive
  if (!elevatedWorld && traffic->emergency) traffic->emergency->judging = !(demo && demo->active);
  const std::string emTip = (!elevatedWorld && traffic->emergency) ? traffic->emergency->tip() : "";
  if (!emTip.empty() && settings.hudRules && !rules->strict && !(demo && demo->active)) {
    tipText = tr(emTip, settings.lang);
    tipUntil = time + 6;
  }
  // (what the roadworks or a closure ahead ask: said once as they come up)
  const std::string roadTip = !elevatedWorld && roadEvents ? roadEvents->takeTip() : "";
  if (!roadTip.empty() && settings.hudRules && !rules->strict && !(demo && demo->active)) {
    tipText = tr(roadTip, settings.lang);
    tipUntil = time + 7;
  }
  // 3.0.0: International Border Checkpoints (KPP / Customs) inspection, barrier lift & breach detection
  if (borderKpp && !walker && !aircraft && !tram && !opens.passenger() &&
      !(offroad && offroad->active) && !(racing && racing->active)) {
    KppVehicleInput kin;
    kin.x = car.x;
    kin.y = car.y;
    kin.z = car.z;
    kin.yaw = v.yaw;
    kin.speed = v.speed;
    kin.length = car.length;
    kin.width = car.width;
    kin.frontOffset = def->outline.front;
    kin.engineRunning = v.engineRunning;
    kin.lowBeam = c.lowBeam;
    kin.isBus = (def->model == "bus" || def->model == "minibus");
    kin.isTruck = !kin.isBus && (isTruck() || def->heavy);
    kin.isCar = !kin.isTruck && !kin.isBus;
    const KppStepResult kr = borderKpp->update(dt, kin);
    if (kr.barrierHit) {
      const double vn = v.vel[0] * kr.hitNormalX + v.vel[2] * kr.hitNormalZ;
      if (vn < 0.0) {
        v.applyImpulse(v.pos[0], v.pos[1], v.pos[2], -kr.hitNormalX * vn * v.spec.mass * 0.85, 0.0,
                       -kr.hitNormalZ * vn * v.spec.mass * 0.85);
      }
      impact = std::max(impact, kr.barrierHitSpeed);
      if (audio) audio->click("crash");
    }
    if (kr.justBreached) {
      if (rules) rules->note("borderBreach", "major", {{"name", kr.checkpointName}}, 8.0);
      if (audio) audio->click("beep");
      tipText = tr("kpp.breach", settings.lang, {{"name", kr.checkpointName}});
      tipUntil = time + 6.0;
    } else if (kr.justCleared) {
      if (audio) {
        audio->click("chime");
        audio->click("beep");
      }
      tipText = tr("kpp.cleared", settings.lang, {{"name", kr.checkpointName}, {"to", kr.toCountry}});
      tipUntil = time + 5.0;
    } else if (kr.nearCheckpoint && !kr.hudKey.empty()) {
      if (kr.hudKey == "kpp.checking") {
        const int secs = std::max(1, static_cast<int>(std::ceil(kr.inspectRemainingS)));
        tipText = tr("kpp.checking", settings.lang, {{"name", kr.checkpointName}, {"sec", secs}});
      } else if (kr.hudKey == "kpp.approach") {
        const int spd = static_cast<int>(std::lround(std::max(20.0, kr.advisorySpeedKmh)));
        tipText = tr("kpp.approach", settings.lang,
                     {{"name", kr.checkpointName}, {"from", kr.fromCountry}, {"to", kr.toCountry}, {"speed", spd}});
      } else {
        tipText = tr(kr.hudKey, settings.lang, {{"name", kr.checkpointName}});
      }
      tipUntil = time + 0.65;
    }
    if (kr.enteredNewCountry && !kr.newCountryIso.empty() && rules) {
      rules->setCountry(kr.newCountryIso);
    }
  }
  if (!elevatedWorld) {
    if (!flyParked) rememberGoodSpot(player);
    if (task) updateTask(dt);
    else if (drill) updateDrill(dt);
    else if (demo) updateDemo(dt, player);
    else updateLesson(dt, player);
    // a crane driven to its stand: the site, the guide
    if (crane) {
      crane->drive(dt, v, c.handbrake > 0.5);
      if (crane->over) {
        finish();
        return;
      }
    }
    if (failT > 0 && time > failT) finish();
  }
}

void Game::rememberGoodSpot(const PlayerState& p) {
  const RuleContext& ctx = rules->context;
  Lane* lane = currentLane();
  if (ctx.onRoad && lane && std::abs(p.speed) < 40 && !ctx.wrongWay && time - lastGood.t > 1.5) {
    lastGood = GoodSpot{{p.x, p.y, p.z, p.yaw}, time};
  }
  // fell off the world or wandered beyond the map: back to the last good place (not during elevated Off-Road / Nürburgring modes)
  if (!(offroad && offroad->active) && !(racing && racing->active) && (std::isnan(app.tiles->heightAt(p.x, p.z)) || p.y < lastGood.y - 60)) resetToRoad();
}

Lane* Game::currentLane() { return rules->laneNow(); }

/**
 * Another vehicle, here and now: a free drive with it begins where the
 * player is (the world stays loaded) – the tram at the nearest stop, the
 * aeroplane at the end of the nearest runway.
 */
void Game::changeVehicle(const VehicleKind& kind) {
  // (2.1.2: also from a lesson – it ends there, a free drive begins – 1.7.7 offers no change in one)
  if (state != "pause" && state != "drive") return;
  const OnFoot* w = walker.get();
  const double x = w ? w->x : mpos[0];
  const double z = w ? w->z : mpos[2];
  endWatch(false);
  if (demo) endDemo("ended");
  settings.vehicle = kind;
  saveSettings(settings);
  // (keep the driver in the changed vehicle even when every new drive normally begins on foot)
  intoParked = true;
  const VehicleDef* k = VEHICLES.find(kind);
  if (k && k->kind == "tram") {
    const TramStopChoice here{"", "", x, z};
    begin("free", 0, true, nullptr, &here);
    return;
  }
  if (k && k->kind == "plane") {
    const std::optional<LandingRunway> near = air ? landingRunway(air->airfields, x, z, 300) : std::nullopt;
    std::optional<RunwayChoice> r;
    if (near) {
      const RunwayStart s = runwayStart(*near->runway, near->fromSecond);
      r = RunwayChoice{.field = near->field->name, .end = runwayEnd(*near->runway, near->fromSecond), .x = s.x, .z = s.z, .yaw = s.yaw};
    }
    begin("free", 0, true, nullptr, nullptr, r ? &*r : nullptr);
    return;
  }
  const AddressHit here{.label = tr("mapPlace", settings.lang), .street = "", .x = x, .z = z, .exact = false};
  begin("free", 0, true, &here);
}

// ------------------------------------------------- places chosen precisely (game/spawncar.ts)
/** A start place at the very place chosen ("place precisely"): it is remembered as such (the original's WeakSet exactSpots). */
SpawnJson Game::exactSpot(const std::string& name, double x, double z) {
  SpawnJson s;
  s.name = name;
  s.x = x;
  s.z = z;
  s.yaw = 0;
  s.kind = "street";
  exactSpots.push_back({x, z});
  // (only the last few can still be asked about: a place chosen is used at once)
  if (exactSpots.size() > 16) exactSpots.erase(exactSpots.begin());
  return s;
}

bool Game::isExactSpot(const SpawnJson& sp) const {
  for (const std::array<double, 2>& e : exactSpots)
    if (e[0] == sp.x && e[1] == sp.z && sp.yaw == 0 && !sp.rough) return true;
  return false;
}

/** Where a drive at an address or a place chosen begins: in front of it on the road – or, "place precisely", at the very place. */
std::optional<SpawnJson> Game::startSpot(const AddressHit& hit) { return settings.placeExact ? std::optional<SpawnJson>(exactSpot(hit.label, hit.x, hit.z)) : spawnAt(hit); }

/** A place chosen precisely, made fit: facing along the road nearest (if one is near), and if it is not free, the nearest free place round it. */
Game::Place Game::fitExact(const Place& sp, const Outline& o) {
  const std::optional<SpawnJson> road = findRoadSpot(*app.world, *lanes, sp.x, sp.z, "", 30, usableLane());
  const double yaw = road ? road->yaw : sp.yaw;
  const std::optional<FreePlace> at = freeNear(sp.x, sp.z, yaw, [this, &o](double x, double z, double y) { return spawnCars->free(x, z, y, &o, false); }, 40);
  return at ? Place{at->x, at->z, at->yaw} : Place{sp.x, sp.z, yaw};
}

/**
 * "Start where I am" (a setting): once, when the game starts, the browser
 * is asked where the player is – on the map, the drive is to begin there
 * (the main menu shows the vehicle there).
 */
void Game::startWhereIAm() {
  if (!settings.startHere) return;
  [](Game* self) -> Task<void> {
    const WorldMetaJson& m = self->app.world->json.meta;
    const LocateResult r = co_await locate(MapBounds{m.minX, m.maxX, m.minZ, m.maxZ});
    const std::string lang = self->settings.lang;
    if (!r.ok) {
      self->hud->message(tr(r.why == "outside" ? "myLocationOutside" : r.why == "denied" ? "myLocationDenied" : "myLocationNone", lang));
      co_return;
    }
    if (self->state != "menu") co_return;
    SpawnJson here;
    here.name = tr("myLocation", lang);
    here.x = r.x;
    here.z = r.z;
    here.yaw = 0;
    here.kind = "street";
    self->hud->menuStartAt(here);
    self->hud->redrawMenu();
  }(this).detach();
}

/**
 * Sign posts that stand on a carriageway where no lane runs (between lanes,
 * a road without lanes of its own – faults of the map the lanes do not
 * see): moved beside it, on their side – onto the pavement, or just beyond
 * the edge where there is none.  Posts in a junction stay (its corners).
 */
void Game::signsBesideRoad(std::vector<SignPost>& signs) {
  World& world = *app.world;
  for (SignPost& p : signs) {
    if (!world.surfaceAt(p.x, p.z, p.y + 1.5, hit) || hit.zone != 0 || !hit.edge || hit.node) continue;
    const Edge& e = *hit.edge;
    const int side = hit.off >= 0 ? 1 : -1;
    const double sw = side > 0 ? e.swL : e.swR;
    const double out = e.width / 2 + (sw > 0 ? 0.55 : 0.9);
    samplePolyline(e.pl, hit.s, smp);
    // (left of the direction (tx, tz) is (tz, −tx))
    p.x = smp.x + smp.tz * out * side;
    p.z = smp.z - smp.tx * out * side;
    const double y = footGround(p.x, p.z, p.y + 1.5);
    if (std::isfinite(y)) p.y = y;
  }
}

/** The height to stand on: active custom landmark ground deck first, then road or pavement, else terrain. */
double Game::footGround(double x, double z, double yRef) {
  const double ty = app.tiles->heightAt(x, z);
  if (landmarks) {
    LandmarkRenderer::GroundHit lh;
    if (landmarks->sampleGround(x, z, yRef, ty, lh)) return lh.y;
  }
  return app.world->surfaceAt(x, z, yRef, hit) ? hit.y : ty;
}

}  // namespace fs
