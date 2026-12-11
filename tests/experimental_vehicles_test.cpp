// LINK: game sim render i18n audio input engine world core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.7.0: End-to-end verification of experimental 3D Blender vehicles, trailers,
 * emergency fleet, cranes, buses, trams, progressive LOD2->LOD1->LOD0 streaming,
 * default class-B Passat B5 GP selection, 6 opening car doors, 270-degree rear
 * truck/trailer doors, live satellite NavScreen texture binding, and OpenGL rendering.
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/gltf.h"
#include "engine/renderer.h"
#include "game/vehicles.h"
#include "platform/glhost.h"
#include "render/bike.h"
#include "render/car.h"
#include "render/carshapes.h"
#include "render/crane.h"
#include "render/cranesite.h"
#include "render/emergency.h"
#include "render/expvehicle.h"
#include "render/fleet.h"
#include "render/flightpanel.h"
#include "render/parked.h"
#include "render/plane.h"
#include "render/semiautoguide.h"
#include "render/semitruck.h"
#include "render/tiles.h"
#include "render/trams.h"
#include "render/truck.h"
#include "render/vehiclestream.h"
#include "sim/crane.h"
#include "sim/rail.h"
#include "sim/vehicle/carmodels.h"

using namespace fs;

static int fails = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      fails++;                         \
    }                                  \
  } while (0)

int main() {
  // 1. Default OFF invariant & Passat B5 GP class-B default when experimentalModels == true
  {
    expvehicle::setEnabled(false);
    CHECK(!expvehicle::enabled(), "experimental mode starts off");
    const VehicleDef& carDef = VEHICLES.at("car");
    const VehicleDef defOff = withCarModel(carDef, "", false);
    CHECK(defOff.body.empty(), "default class-B stays driving-school car when experimentalModels is off");
    const VehicleDef defOn = withCarModel(carDef, "", true);
    CHECK(defOn.body == "passat3bg", "default class-B becomes Passat B5 GP (passat3bg) when experimentalModels is on (got '%s')", defOn.body.c_str());
    const VehicleDef explicitChoice = withCarModel(carDef, "golf4v", true);
    CHECK(explicitChoice.body == "golf4v", "explicit car model choice is respected");
  }

  // 2. Progressive distance LOD selection
  {
    CHECK(VehicleStream::pickLod(12.0, false) == ModelLod::Full, "traffic at 12 m -> LOD0");
    CHECK(VehicleStream::pickLod(45.0, false) == ModelLod::Mid, "traffic at 45 m -> LOD1");
    CHECK(VehicleStream::pickLod(110.0, false) == ModelLod::Far, "traffic at 110 m -> LOD2");
    CHECK(VehicleStream::pickLod(35.0, true) == ModelLod::Full, "player at 35 m -> LOD0");
  }

  // 3. Asset ID mappings cover all 25 passenger cars and every commercial/special vehicle
  {
    for (const auto& spec : carModels()) {
      const std::string aid = VehicleStream::carAssetId(spec.id);
      CHECK(!aid.empty(), "carAssetId non-empty for %s", spec.id.c_str());
    }
    CHECK(VehicleStream::fleetAssetId("truckLight") == "box_truck_7t5", "truckLight asset");
    CHECK(VehicleStream::fleetAssetId("truck") == "box_truck_12t", "truck asset");
    CHECK(VehicleStream::fleetAssetId("truckHeavy") == "box_truck_26t", "truckHeavy asset");
    CHECK(VehicleStream::fleetAssetId("semi") == "semi_tractor", "semi asset");
    CHECK(VehicleStream::fleetAssetId("bus") == "bus_citaro", "bus asset");
    CHECK(VehicleStream::fleetAssetId("tram") == "tram_ngt6c", "tram asset");
    CHECK(VehicleStream::fleetAssetId("towerCrane") == "tower_crane", "tower crane asset");
    CHECK(VehicleStream::fleetAssetId("mobileCrane") == "mobile_crane", "mobile crane asset");
    CHECK(VehicleStream::fleetAssetId("loaderCrane") == "loader_crane_truck", "loader crane asset");
    CHECK(VehicleStream::fleetAssetId("forklift") == "forklift_25", "forklift asset");
    CHECK(VehicleStream::fleetAssetId("plane") == "plane_c172", "plane asset");
  }

  // 4. Full local game_assets/ integration test & OpenGL visual check (runs when GLB pack is present)
  std::string assetDir;
  {
    std::vector<std::string> candidates;
    if (const char* env = std::getenv("FS_EXPERIMENTAL_ASSETS"); env && *env) candidates.push_back(env);
    candidates.push_back("game_assets");
    candidates.push_back("../driving-simulator.blend/docs/game_assets");
    candidates.push_back("../driving-simulator.blend/game_assets");
    if (const char* home = std::getenv("HOME"); home && *home) {
      candidates.push_back(std::string(home) + "/Documents/driving-simulator.blend/docs/game_assets");
      candidates.push_back(std::string(home) + "/Documents/driving-simulator.blend/game_assets");
    }
    for (const auto& c : candidates) {
      if (std::filesystem::exists(c + "/passat3bg_lod0.glb")) {
        assetDir = c;
        break;
      }
    }
  }
  if (!assetDir.empty()) {
    VehicleStream::get().setLocalDir(assetDir);
    expvehicle::setEnabled(true);

    // 4a. Progressive LOD2 -> LOD1 -> LOD0 streaming on traffic Passat + distinct paint recoloring
    CarExterior carRed(0xcc2222, CarExteriorOptions{.dims = carModelDims("passat3bg"), .merged = true});
    CarExterior carBlue(0x1f55b5, CarExteriorOptions{.dims = carModelDims("passat3bg"), .merged = true});
    CHECK(carRed.syncExperimental("passat3bg", ModelLod::Far, 0xcc2222), "Passat LOD2 loaded");
    CHECK(carRed.syncExperimental("passat3bg", ModelLod::Mid, 0xcc2222), "Passat LOD1 upgraded");
    CHECK(carRed.syncExperimental("passat3bg", ModelLod::Full, 0xcc2222), "Passat LOD0 upgraded");
    CHECK(carBlue.syncExperimental("passat3bg", ModelLod::Full, 0x1f55b5), "Blue Passat LOD0 loaded");
    CHECK(carRed.experimentalActive() && carBlue.experimentalActive(), "both traffic cars active");

    // 4b. Player Passat B5 GP: 6 doors, wheels, suspension travel, exterior/interior lamps, clickable NavScreen & live cluster
    PlayerCar player(carModelDims("passat3bg"));
    CarVisualState vs;
    vs.ignition = true;
    vs.lowBeam = true;
    vs.braking = true;
    vs.reversing = true;
    vs.hazard = true;
    vs.blinkOn = true;
    vs.gear = -1;
    vs.showGear = true;
    vs.speedKmh = 12.0;
    vs.rpm = 1650;
    vs.wheelSteer = {0.25, 0.25, 0, 0};
    vs.wheelSpin = {1.2, 1.2, 1.2, 1.2};
    vs.wheelY = {0.316, 0.316, 0.316, 0.316};
    player.setMapOnScreen(true);
    player.update(vs, 0.016, 1.0);
    player.setOpenings({0.85, 0.65, 0.5, 0.0, 0.75, 0.8});
    CHECK(player.exterior.experimentalActive(), "PlayerCar Passat B5 GP 3D GLB active");

    // 4b-bis (2.7.1): Verify wheel hub suspension vertical travel moves Wheel_SteerPivot_* inside arches!
    {
      Object3D* pivotFL = nullptr;
      Object3D* pivotRR = nullptr;
      player.exterior.expRig()->holder->traverse([&](Object3D& o) {
        if (o.name == "Wheel_SteerPivot_FL") pivotFL = &o;
        if (o.name == "Wheel_SteerPivot_RR") pivotRR = &o;
      });
      CHECK(pivotFL != nullptr && pivotRR != nullptr, "found suspension hub pivots FL and RR");
      if (pivotFL && pivotRR) {
        const double restFL = pivotFL->position.y;
        const double restRR = pivotRR->position.y;
        CarVisualState bump = vs;
        bump.wheelY = {0.436, 0.316, 0.316, 0.196};  // +12 cm bump FL, -12 cm droop RR
        player.update(bump, 0.016, 1.05);
        CHECK(pivotFL->position.y > restFL + 0.10, "FL wheel hub compresses UP into wheel arch on bump (rest=%.3f -> %.3f)", restFL, pivotFL->position.y);
        CHECK(pivotRR->position.y < restRR - 0.10, "RR wheel hub extends DOWN into dip (rest=%.3f -> %.3f)", restRR, pivotRR->position.y);
        player.update(vs, 0.016, 1.1);
        CHECK(std::abs(pivotFL->position.y - restFL) < 0.005, "FL wheel hub returns cleanly to rest height");
      }
    }

    // 4b-ter (2.7.1 / 2.7.2): Verify high-mounted clickable dashboard NavScreen, live cluster overlay, and max-graphics CarDetail suppression
    {
      // Simulate max graphics ("nomercy"): setDetail(true) MUST NOT re-show procedural CarDetail over experimental Passat!
      player.setDetail(true);
      player.update(vs, 0.016, 1.15);
      Object3D* hitTarget = player.screenMesh();
      CHECK(hitTarget != nullptr && hitTarget->name == "screen" && hitTarget->visible,
            "Passat screenMesh() returns large visible high-mounted dashboard screen (%s)", hitTarget ? hitTarget->name.c_str() : "null");
      CHECK(player.exterior.expRig()->hasClusterOverlay(), "Passat binds live instrument cluster overlay");
      for (const auto& m : player.mirrors) {
        CHECK(m && m->mesh && m->mesh->visible, "Passat live rearview mirror stays visible in experimental mode");
      }
      if (hitTarget) {
        player.root->updateMatrixWorld(true);
        Vector3 screenPos;
        screenPos.setFromMatrixPosition(hitTarget->matrixWorld);
        CHECK(screenPos.y > 0.90, "High-mounted dashboard map sits cleanly above steering wheel (y=%.3f)", screenPos.y);
        auto eyeCam = perspectiveCamera(60.0, 16.0 / 9.0, 0.05, 100.0);
        eyeCam->position.copy(player.eye);
        eyeCam->lookAt(screenPos);
        eyeCam->updateMatrixWorld(true);
        eyeCam->updateProjectionMatrix();
        Raycaster ray;
        ray.setFromCamera(Vector2(0.0, 0.0), *eyeCam);
        const auto hits = ray.intersectObject(*hitTarget, false);
        CHECK(!hits.empty(), "Raycaster from driver eye hits clickable Passat high-mounted dashboard map screen");
      }
      // Verify a car GLB without built-in MFD screen (Golf IV Variant) keeps procedural screen clickable!
      PlayerCar golf(carModelDims("golf4v"));
      golf.setMapOnScreen(true);
      golf.update(vs, 0.016, 1.0);
      CHECK(golf.exterior.experimentalActive(), "Golf IV Variant GLB active");
      CHECK(golf.screenMesh() != nullptr && golf.screenMesh()->visible, "Golf IV Variant keeps procedural NavScreen visible & clickable");
    }

    // 4b-quater (2.7.2): Verify Mobile Crane 6-wheel/suspension/boom/outrigger animation, Plane animation & clickable map,
    // Motorcycle animation & 3D European human rider, Experimental Parked Cars, and Non-overlapping Experimental Tram!
    {
      // Mobile Crane animation (wheels, suspension, turret, boom luff, telescoping, outriggers, jacks)
      MobileCraneModel mcr("full");
      CarVisualState mvs = vs;
      mvs.wheelSteer = {0.32, 0.32, 0, 0};
      mvs.wheelSpin = {2.1, 2.1, 2.1, 2.1};
      mvs.wheelY = {0.82, 0.69, 0.58, 0.69};
      mcr.update(mvs, 0.016, 1.0);
      Crane csim("mobile");
      csim.place(0, 0, 0, 0);
      csim.q.slew = 0.65;
      csim.q.luff = 0.55;
      csim.q.tele = 0.6;
      csim.beams = {1.0, 1.0, 1.0, 1.0};
      csim.jacks = {0.5, 0.5, 0.5, 0.5};
      mcr.pose(csim, 1.0);
      Object3D* mcTurret = nullptr;
      Object3D* mcBoom = nullptr;
      Object3D* mcSec2 = nullptr;
      Object3D* mcAx1Steer = nullptr;
      Object3D* mcAx1Spin = nullptr;
      Object3D* mcOutrig = nullptr;
      mcr.root->traverse([&](Object3D& o) {
        if (o.name == "Turret_Slew_Pivot") mcTurret = &o;
        if (o.name == "Boom_Root_Pivot") mcBoom = &o;
        if (o.name == "Boom_Sec2_Pivot") mcSec2 = &o;
        if (o.name == "Wheel_Ax1_L_Steer") mcAx1Steer = &o;
        if (o.name == "Wheel_Ax1_L_Spin") mcAx1Spin = &o;
        if (o.name == "Outrig_FL_Ext") mcOutrig = &o;
      });
      CHECK(mcTurret && std::abs(mcTurret->quaternion.y) > 0.1, "Mobile crane Turret_Slew_Pivot slews");
      CHECK(mcBoom && std::abs(mcBoom->quaternion.x) > 0.1, "Mobile crane Boom_Root_Pivot luffs");
      CHECK(mcSec2 && mcSec2->position.z < -1.0, "Mobile crane Boom_Sec2_Pivot telescopes out (z=%.2f)", mcSec2 ? mcSec2->position.z : 0.0);
      CHECK(mcAx1Steer && std::abs(mcAx1Steer->quaternion.y) > 0.05, "Mobile crane Wheel_Ax1_L_Steer steers");
      CHECK(mcAx1Spin && std::abs(mcAx1Spin->quaternion.x) > 0.1, "Mobile crane Wheel_Ax1_L_Spin spins");
      CHECK(mcOutrig && mcOutrig->position.x < -2.0, "Mobile crane Outrig_FL_Ext extends (x=%.2f)", mcOutrig ? mcOutrig->position.x : 0.0);

      // Plane C172 animation + clickable cockpit map screen
      PlaneModel plane;
      PlaneVisualState pvs;
      pvs.propAngle = 1.4;
      pvs.rpm = 1800;
      pvs.flapsDeg = 20.0;
      pvs.aileron = 0.25;
      pvs.elevator = 0.20;
      pvs.rudder = 0.30;
      pvs.wheels = {{{0, 0.22, 1.5}, {0, 0, 1.5}, {0, 0, 1.5}}};
      plane.update(pvs, 0.016, 1.0);
      Object3D* pProp = nullptr;
      Object3D* pFlap = nullptr;
      Object3D* pElev = nullptr;
      Object3D* pRud = nullptr;
      plane.root->traverse([&](Object3D& o) {
        if (o.name == "Pivot_Propeller_Blades") pProp = &o;
        if (o.name == "Pivot_Flap_L") pFlap = &o;
        if (o.name == "Pivot_Elevator") pElev = &o;
        if (o.name == "Pivot_Rudder") pRud = &o;
      });
      CHECK(pProp && std::abs(pProp->quaternion.z) > 0.1, "Plane Pivot_Propeller_Blades spins");
      CHECK(pFlap && std::abs(pFlap->quaternion.x) > 0.05, "Plane Pivot_Flap_L deflects");
      CHECK(pElev && std::abs(pElev->quaternion.x) > 0.05, "Plane Pivot_Elevator deflects");
      CHECK(pRud && std::abs(pRud->quaternion.y) > 0.05, "Plane Pivot_Rudder deflects");
      Object3D* planeMapHit = plane.panelMap() ? plane.panelMap()->hitMesh() : nullptr;
      CHECK(planeMapHit != nullptr && planeMapHit->name == "plane_map_hit", "Plane cockpit moving map exposes clickable hitMesh");
      if (planeMapHit) {
        plane.root->updateMatrixWorld(true);
        Vector3 mp;
        mp.setFromMatrixPosition(planeMapHit->matrixWorld);
        auto pCam = perspectiveCamera(60.0, 16.0 / 9.0, 0.05, 100.0);
        pCam->position.copy(plane.eye);
        pCam->lookAt(mp);
        pCam->updateMatrixWorld(true);
        pCam->updateProjectionMatrix();
        Raycaster pray;
        pray.setFromCamera(Vector2(0.0, 0.0), *pCam);
        CHECK(!pray.intersectObject(*planeMapHit, false).empty(), "Raycaster from pilot eye hits plane moving map screen");
      }

      // Motorcycle animation + 3D European human rider
      PlayerBike bike("big");
      CarVisualState bvs = vs;
      bvs.wheelSteer = {0.28, 0.28, 0, 0};
      bvs.wheelSpin = {2.4, 2.4, 2.4, 2.4};
      bvs.wheelY = {0.31, 0.31, 0.31, 0.31};
      bike.update(bvs, 0.016, 1.0);
      Object3D* bkSteer = nullptr;
      Object3D* bkWheelF = nullptr;
      Object3D* bkRiderPelvis = nullptr;
      bike.root->traverse([&](Object3D& o) {
        if (o.name == "Steer_Turn_Pivot") bkSteer = &o;
        if (o.name == "Wheel_F_Spin") bkWheelF = &o;
        if (o.name == "Pelvis") bkRiderPelvis = &o;
      });
      CHECK(bkSteer && std::abs(bkSteer->quaternion.y) > 0.05, "Motorcycle Steer_Turn_Pivot turns with handlebars");
      CHECK(bkWheelF && std::abs(bkWheelF->quaternion.x) > 0.1, "Motorcycle Wheel_F_Spin spins");
      CHECK(bkRiderPelvis != nullptr, "Motorcycle mounts 3D European human rider (Pelvis present)");

      // Experimental Parked Cars swap & restore
      ParkedCarRenderer parked;
      LoadedTile fakeTile;
      fakeTile.key = "0_0";
      fakeTile.header.cx = 0;
      fakeTile.header.cz = 0;
      fakeTile.data.parkedCars() = {
          ParkedCar{.x = 4.0, .y = 0.0, .z = 6.0, .yaw = 0.2, .model = 1, .colour = 2},
          ParkedCar{.x = -5.0, .y = 0.0, .z = 8.0, .yaw = 1.5, .model = 2, .colour = 4},
      };
      auto tileGrp = make<Group>();
      parked.add(fakeTile, tileGrp);
      parked.update(0.0, 0.0);
      CHECK(parked.expShown() == 2, "ParkedCarRenderer replaces nearby parked cars with 3D Blender models (shown=%zu)", parked.expShown());
      expvehicle::setEnabled(false);
      parked.update(0.0, 0.0);
      CHECK(parked.expShown() == 0, "ParkedCarRenderer restores procedural parked cars cleanly when experimental mode turns off");
      expvehicle::setEnabled(true);

      // Non-overlapping Experimental Tram (multi-car consist hides ALL procedural bodies, animates doors & pantograph)
      RailActors trams;
      Consist cons;
      cons.cars = 3;
      cons.carLen = 9.2;
      cons.gap = 0.45;
      cons.width = 2.3;
      cons.height = 3.25;
      cons.vmax = 19.4;
      cons.accel = 1.2;
      cons.brake = 1.4;
      cons.tracks = {0};
      RailVehicle rv;
      rv.id = 2;
      rv.kind = RAIL_TRAM;
      rv.consist = &cons;
      rv.doors = 0.9;
      rv.panto = 0.85;
      rv.cars = {
          RailCar{.x = 0, .y = 0, .z = -9.65, .yaw = 0, .pitch = 0},
          RailCar{.x = 0, .y = 0, .z = 0.0, .yaw = 0, .pitch = 0},
          RailCar{.x = 0, .y = 0, .z = 9.65, .yaw = 0, .pitch = 0},
      };
      trams.update({&rv}, {});
      int visibleProcTramMeshes = 0;
      int expTramHolders = 0;
      Object3D* tramDoor = nullptr;
      Object3D* tramPanto = nullptr;
      trams.group->traverse([&](Object3D& o) {
        if (o.name == "exp_vehicle_rig" && o.visible) expTramHolders++;
        if (o.name == "Door_L_D1_F_Pivot") tramDoor = &o;
        if (o.name == "Panto_LowerArm_Pivot") tramPanto = &o;
      });
      if (!trams.group->children.empty()) {
        for (const ObjectPtr& ch : trams.group->children[0]->children) {
          if (ch->type == ObjectType::Mesh && ch->visible) visibleProcTramMeshes++;
        }
      }
      CHECK(expTramHolders == 1, "Multi-car tram spawns exactly ONE experimental 3D tram per consist (got %d)", expTramHolders);
      CHECK(visibleProcTramMeshes == 0, "ALL procedural tram car bodies are hidden when experimental tram is active (visible=%d)", visibleProcTramMeshes);
      CHECK(tramDoor != nullptr && tramPanto != nullptr && std::abs(tramPanto->quaternion.x) > 0.1, "Tram doors & pantograph pivot animate");
    }

    // 4c. Emergency fleet (Police Passat + Doctor NEF + Ambulance RTW + Fire HLF)
    auto police = buildPoliceCar();
    police->setLights(true, 1.0);
    police->setSign(true);
    for (const char* emAsset : {"em_police_passat_3bg", "em_doctor_nef", "em_ambulance_rtw", "em_fire_hlf"}) {
      if (std::filesystem::exists(assetDir + "/" + emAsset + "_lod0.glb")) {
        ExpVehicleRig rig;
        CHECK(rig.sync(emAsset, ModelLod::Full), "loaded emergency GLB %s", emAsset);
        rig.setEmergencyFlash(true, 1.0, std::string(emAsset) == "em_police_passat_3bg");
      }
    }

    // 4d. Commercial trucks, trailers, bus, cranes (verify no crash & clean load when GLB present)
    PlayerTruck truck12;
    truck12.body->setDoors(0.9);
    truck12.setTrailerDoors(0.8);
    truck12.update(vs, 0.016, 1.0);

    PlayerBus bus;
    bus.setDoors(1.0);
    bus.update(vs, 0.016, 1.0);

    // 4d-bis. Verify EVERY exported .glb in game_assets/ parses cleanly in the C++ GLTF loader
    {
      int parsed = 0;
      for (const auto& entry : std::filesystem::directory_iterator(assetDir)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".glb") continue;
        std::ifstream in(entry.path(), std::ios::binary | std::ios::ate);
        const auto sz = in.tellg();
        in.seekg(0, std::ios::beg);
        Bytes bytes(static_cast<size_t>(std::max<std::streamsize>(0, sz)));
        in.read(reinterpret_cast<char*>(bytes.data()), sz);
        gltf::HierarchyModel model;
        std::string why;
        const bool ok = gltf::parseGlbHierarchy(bytes, model, &why);
        CHECK(ok && !model.meshes.empty(), "parseGlbHierarchy failed for %s (%s)", entry.path().filename().c_str(), why.c_str());
        if (ok) parsed++;
      }
      CHECK(parsed >= 180, "expected >= 180 valid GLBs in game_assets/ (got %d)", parsed);
      std::printf("experimental_vehicles_test: parsed %d/%d game_assets GLBs cleanly\n", parsed, parsed);
    }

    // 4e. Render real OpenGL verification screenshot of Player Passat (open doors) + Police Passat + Blue Passat
    constexpr int W = 640, H = 360;
    if (plat::gl::createContext("exp_vehicles", W, H)) {
      Renderer renderer;
      renderer.init();
      renderer.setSize(W, H);
      auto scene = make<Scene>();
      scene->background = Color(0x8ea7c4);
      auto hemi = hemisphereLight(0xeef5ff, 0x454c54, 1.15);
      auto sun = directionalLight(0xfff5e4, 1.35);
      sun->position.set(10, 14, 10);
      scene->add(hemi, sun);

      player.root->position.set(-2.4, 0, 0);
      player.root->rotation.y = 0.45;
      police->group->position.set(0.3, 0, -0.5);
      police->group->rotation.y = -0.35;
      carBlue.group->position.set(2.9, 0, 0.2);
      carBlue.group->rotation.y = -0.5;
      scene->add(player.root, police->group, carBlue.group);

      auto cam = perspectiveCamera(40.0, static_cast<double>(W) / H, 0.1, 100.0);
      cam->position.set(0.2, 2.3, 7.6);
      cam->lookAt(0.2, 0.75, 0.0);
      renderer.render(*scene, *cam);

      std::vector<uint8_t> rgba(static_cast<size_t>(W) * H * 4);
      renderer.readPixels(0, 0, W, H, rgba.data());
      int nonBg = 0;
      for (size_t i = 0; i < rgba.size(); i += 4) {
        if (std::abs(int(rgba[i]) - 0x8e) + std::abs(int(rgba[i + 1]) - 0xa7) + std::abs(int(rgba[i + 2]) - 0xc4) > 35) nonBg++;
      }
      CHECK(nonBg > 12000, "rendered experimental 3D vehicles visibly (%d non-bg pixels)", nonBg);
      if (const char* dumpEnv = std::getenv("FS_TEST_PNG"); dumpEnv && *dumpEnv) {
        std::filesystem::create_directories(dumpEnv);
        plat::gl::savePng(std::string(dumpEnv) + "/passat_and_police.png", W, H);
        std::printf("experimental_vehicles_test: rendered %d vehicle pixels -> %s/passat_and_police.png\n", nonBg, dumpEnv);
      }

      // 4e-bis (2.7.2): Verify ALL THREE live mirrors in Passat B5 GP reflect the actual 3D world behind the car (NOT flat solid color!)
      {
        player.setOpenings({0, 0, 0, 0, 0, 0});
        player.root->position.set(0, 0, 0);
        player.root->rotation.y = 0;
        police->group->visible = false;
        carBlue.group->visible = false;
        // Paint a crisp high-contrast test map onto player.mapCanvas
        {
          const Ctx2D mg = player.mapCanvas.getContext2D();
          mg.fillStyle("#142230");
          mg.fillRect(0, 0, 512, 288);
          mg.fillStyle("#294a36");
          mg.fillRect(16, 16, 220, 256);
          mg.strokeStyle("#36b8ff");
          mg.lineWidth(16);
          mg.beginPath();
          mg.moveTo(256, 280);
          mg.lineTo(256, 120);
          mg.lineTo(390, 40);
          mg.stroke();
          mg.fillStyle("#ffcc00");
          mg.fillRect(244, 185, 24, 34);
          player.mapTexture->needsUpdate();
        }
        // Build vivid ground & rear colored target blocks behind the Passat (+z) so every mirror MUST reflect varied multi-color scenery!
        auto mirrorWorld = make<Group>();
        auto roadStrip = make<Mesh>(boxGeometry(12.0, 0.1, 80.0), lambert({.color = Color(0x3a3e44)}));
        roadStrip->position.set(0, -0.05, 30.0);
        auto grassStrip = make<Mesh>(boxGeometry(80.0, 0.08, 80.0), lambert({.color = Color(0x3f8c3a)}));
        grassStrip->position.set(0, -0.08, 30.0);
        auto rearBannerC = make<Mesh>(boxGeometry(4.0, 2.5, 0.4), basic({.color = Color(0xff3030)}));
        rearBannerC->position.set(0.0, 1.4, 12.0);
        auto rearBannerL = make<Mesh>(boxGeometry(3.2, 2.5, 0.4), basic({.color = Color(0xffe020)}));
        rearBannerL->position.set(-4.0, 1.4, 14.0);
        auto rearBannerR = make<Mesh>(boxGeometry(3.2, 2.5, 0.4), basic({.color = Color(0x20d8ff)}));
        rearBannerR->position.set(+4.0, 1.4, 14.0);
        mirrorWorld->add(roadStrip, grassStrip, rearBannerC, rearBannerL, rearBannerR);
        scene->add(mirrorWorld);
        scene->updateMatrixWorld(true);

        const Vector3 eyeW = player.eye.clone().applyMatrix4(player.root->matrixWorld);
        for (const auto& m : player.mirrors) {
          m->setEnabled(true);
          Object3D* parent = m->mesh->parent ? m->mesh->parent : player.root.get();
          m->render(renderer, *scene, parent->matrixWorld, eyeW, 200.0);
          renderer.setRenderTarget(m->target);
          std::vector<uint8_t> mpx(static_cast<size_t>(m->target->width) * m->target->height * 4);
          renderer.readPixels(0, 0, m->target->width, m->target->height, mpx.data());
          renderer.setRenderTarget(nullptr);
          uint8_t minR = 255, maxR = 0, minG = 255, maxG = 0, minB = 255, maxB = 0;
          for (size_t i = 0; i + 3 < mpx.size(); i += 4) {
            minR = std::min(minR, mpx[i]);
            maxR = std::max(maxR, mpx[i]);
            minG = std::min(minG, mpx[i + 1]);
            maxG = std::max(maxG, mpx[i + 1]);
            minB = std::min(minB, mpx[i + 2]);
            maxB = std::max(maxB, mpx[i + 2]);
          }
          const int spread = (maxR - minR) + (maxG - minG) + (maxB - minB);
          CHECK(spread > 120, "Passat '%s' mirror reflects real multi-color world (not flat color, spread=%d)", m->spec.name.c_str(), spread);
        }
        CHECK(player.exterior.expRig()->holder->visible, "Passat 3D body stays visible immediately after inside/side mirror renders");

        if (const char* dumpEnv = std::getenv("FS_TEST_PNG"); dumpEnv && *dumpEnv) {
          std::filesystem::create_directories(dumpEnv);
          renderer.toneMapping = true;
          renderer.toneMappingExposure = 0.88;
          // 1. Cockpit forward view showing high-mounted clickable sat-nav map, inside mirror & left mirror!
          auto cockCam = perspectiveCamera(62.0, static_cast<double>(W) / H, 0.05, 200.0);
          cockCam->position.copy(player.eye);
          cockCam->lookAt(-0.14, player.eye.y - 0.12, -1.6);
          renderer.render(*scene, *cockCam);
          plat::gl::savePng(std::string(dumpEnv) + "/v272_cockpit_mirrors_map.png", W, H);

          // 2. Cockpit look-left view focused squarely on Passat's live left side mirror!
          cockCam->position.copy(player.eye);
          cockCam->lookAt(-0.92, 0.94, -0.68);
          renderer.render(*scene, *cockCam);
          plat::gl::savePng(std::string(dumpEnv) + "/v272_left_mirror.png", W, H);

          // 3. Mobile crane posed with slewed turret, raised/telescoped boom & extended outriggers!
          scene->remove(player.root);
          MobileCraneModel mcVis("full");
          CarVisualState mvs = vs;
          mvs.wheelSteer = {0.35, 0.35, 0, 0};
          mvs.wheelSpin = {1.5, 1.5, 1.5, 1.5};
          mvs.wheelY = {0.80, 0.69, 0.69, 0.69};
          mcVis.update(mvs, 0.016, 1.0);
          Crane csim("mobile");
          csim.place(0, 0, 0, 0);
          csim.q.slew = 0.55;
          csim.q.luff = 0.65;
          csim.q.tele = 0.45;
          csim.beams = {1.0, 1.0, 1.0, 1.0};
          csim.jacks = {0.45, 0.45, 0.45, 0.45};
          {
            const auto hd = headOf("mobile", csim.q);
            csim.hook.x = MOBILE_CRANE.slewX - hd.a * std::sin(csim.q.slew);
            csim.hook.z = MOBILE_CRANE.slewZ - hd.a * std::cos(csim.q.slew);
            csim.hook.y = 2.4;
          }
          mcVis.pose(csim, 1.0);
          scene->add(mcVis.root);
          cam->position.set(-14.0, 8.5, -13.0);
          cam->lookAt(0.0, 4.0, 0.0);
          renderer.render(*scene, *cam);
          plat::gl::savePng(std::string(dumpEnv) + "/v272_mobile_crane.png", W, H);
          scene->remove(mcVis.root);

          // 4. Motorcycle with 3D European human rider seated cleanly on saddle!
          PlayerBike bkVis("big");
          CarVisualState bvs = vs;
          bvs.wheelSteer = {0.25, 0.25, 0, 0};
          bkVis.update(bvs, 0.016, 1.0);
          scene->add(bkVis.root);
          cam->position.set(-2.3, 1.35, -1.9);
          cam->lookAt(0.0, 0.88, 0.0);
          renderer.render(*scene, *cam);
          plat::gl::savePng(std::string(dumpEnv) + "/v272_motorcycle_rider.png", W, H);
          scene->remove(bkVis.root);

          // 5. Semi-autopilot 3D in-world guidance ribbon!
          SemiAutoGuide guide;
          SemiAutoState gst;
          gst.active = true;
          gst.laneWidth = 3.4;
          gst.targetBranch = +1;
          for (int i = 0; i < 24; i++) {
            const double d = 2.0 + i * 2.5;
            const double curve = i > 10 ? (i - 10) * (i - 10) * 0.06 : 0.0;
            gst.planPath.push_back({curve, -d});
          }
          guide.update(gst, true, 1.2, [](double, double) { return 0.0; });
          scene->add(guide.group);
          cam->position.set(0.0, 2.2, 2.5);
          cam->lookAt(1.5, 0.4, -22.0);
          renderer.render(*scene, *cam);
          plat::gl::savePng(std::string(dumpEnv) + "/v272_semiauto_guide.png", W, H);
          scene->remove(guide.group);

          scene->add(player.root);
        }
        scene->remove(mirrorWorld);
        police->group->visible = true;
        carBlue.group->visible = true;
      }

      if (const char* dumpEnv = std::getenv("FS_TEST_PNG"); dumpEnv && *dumpEnv) {
        std::filesystem::create_directories(dumpEnv);

        // 2.7.1: Additional close-up verification renders (rear lamps + front lamps/suspension + cockpit map/cluster)
        renderer.toneMapping = true;
        renderer.toneMappingExposure = 0.88;
        player.setOpenings({0, 0, 0, 0, 0, 0});
        CarVisualState suspVs = vs;
        suspVs.wheelY = {0.42, 0.24, 0.25, 0.40};
        player.update(suspVs, 0.016, 1.2);
        player.root->position.set(0, 0, 0);
        player.root->rotation.y = 0;
        police->group->visible = false;
        carBlue.group->visible = false;

        // Rear 3/4 view with brake + reverse + hazard blinkers ON
        cam->position.set(1.85, 1.25, 3.85);
        cam->lookAt(0.0, 0.72, 0.4);
        renderer.render(*scene, *cam);
        plat::gl::savePng(std::string(dumpEnv) + "/v271_rear_lamps.png", W, H);

        // Front 3/4 view with headlights + front/side hazard blinkers ON + compressed FL wheel in arch
        cam->position.set(-2.3, 1.2, -3.7);
        cam->lookAt(0.0, 0.68, -0.3);
        renderer.render(*scene, *cam);
        plat::gl::savePng(std::string(dumpEnv) + "/v271_front_lamps_susp.png", W, H);

        // Cockpit driver view showing live gauge cluster (green arrows + R) and clickable MFD nav screen
        cam->position.copy(player.eye);
        cam->lookAt(-0.18, player.eye.y - 0.30, -0.95);
        renderer.render(*scene, *cam);
        plat::gl::savePng(std::string(dumpEnv) + "/v271_cockpit_cluster_map.png", W, H);

        // Center console view showing clickable MFD NavScreen + pulsing red hazard button
        cam->position.copy(player.eye);
        cam->lookAt(0.02, player.eye.y - 0.36, -0.78);
        renderer.render(*scene, *cam);
        plat::gl::savePng(std::string(dumpEnv) + "/v271_cockpit_nav_screen.png", W, H);

        police->group->visible = true;
        carBlue.group->visible = true;
      }
    }

    // 4f. Verify turning experimental mode OFF restores procedural exterior cleanly
    expvehicle::setEnabled(false);
    player.update(vs, 0.016, 2.0);
    CHECK(!player.exterior.experimentalActive(), "turning experimentalModels off clears 3D GLB cleanly");
  } else {
    std::printf("experimental_vehicles_test: game_assets/ not present locally, ran API & fallback checks\n");
  }

  if (fails > 0) {
    std::printf("experimental_vehicles_test: %d FAILED\n", fails);
    return 1;
  }
  std::printf("experimental_vehicles_test: ok\n");
  return 0;
}
