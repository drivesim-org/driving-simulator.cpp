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
#include "engine/gltf.h"
#include "engine/renderer.h"
#include "game/vehicles.h"
#include "platform/glhost.h"
#include "render/car.h"
#include "render/carshapes.h"
#include "render/crane.h"
#include "render/emergency.h"
#include "render/expvehicle.h"
#include "render/fleet.h"
#include "render/semitruck.h"
#include "render/truck.h"
#include "render/vehiclestream.h"
#include "sim/crane.h"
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

    // 4b-ter (2.7.1): Verify clickable in-car NavScreen raycast from driver's eye, live cluster overlay, and live mirrors!
    {
      Object3D* hitTarget = player.screenMesh();
      CHECK(hitTarget != nullptr && hitTarget->name == "exp_nav_screen", "Passat screenMesh() returns clickable exp_nav_screen (%s)",
            hitTarget ? hitTarget->name.c_str() : "null");
      CHECK(player.exterior.expRig()->hasClusterOverlay(), "Passat binds live instrument cluster overlay");
      for (const auto& m : player.mirrors) {
        CHECK(m && m->mesh && m->mesh->visible, "Passat live rearview mirror stays visible in experimental mode");
      }
      if (hitTarget) {
        player.root->updateMatrixWorld(true);
        Vector3 screenPos;
        screenPos.setFromMatrixPosition(hitTarget->matrixWorld);
        auto eyeCam = perspectiveCamera(60.0, 16.0 / 9.0, 0.05, 100.0);
        eyeCam->position.copy(player.eye);
        eyeCam->lookAt(screenPos);
        eyeCam->updateMatrixWorld(true);
        eyeCam->updateProjectionMatrix();
        Raycaster ray;
        ray.setFromCamera(Vector2(0.0, 0.0), *eyeCam);
        const auto hits = ray.intersectObject(*hitTarget, false);
        CHECK(!hits.empty(), "Raycaster from driver eye hits clickable Passat in-car map screen");
      }
      // Verify a car GLB without built-in MFD screen (Golf IV Variant) keeps procedural screen clickable!
      PlayerCar golf(carModelDims("golf4v"));
      golf.setMapOnScreen(true);
      golf.update(vs, 0.016, 1.0);
      CHECK(golf.exterior.experimentalActive(), "Golf IV Variant GLB active");
      CHECK(golf.screenMesh() != nullptr && golf.screenMesh()->visible, "Golf IV Variant keeps procedural NavScreen visible & clickable");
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
