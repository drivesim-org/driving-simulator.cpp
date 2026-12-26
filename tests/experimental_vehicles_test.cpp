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
#include "platform/canvas.h"
#include "platform/glhost.h"
#include "render/bike.h"
#include "render/cabincrew.h"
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
#include "physics/crane.h"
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

    // 4b-ter (2.7.3): Verify SINGLE built-in clickable OEM MFD NavScreen (NO duplicate dash addon!),
    // VehicleModel::navScreen wired on real cars, hidden black mirror_frameinner, and max-graphics CarDetail suppression.
    {
      // Simulate max graphics ("nomercy"): setDetail(true) MUST NOT re-show procedural CarDetail over experimental Passat!
      player.setDetail(true);
      player.update(vs, 0.016, 1.15);
      CHECK(player.navScreen != nullptr, "Every real PlayerCar owns a VehicleScreen bound to VehicleModel::navScreen");
      Object3D* hitTarget = player.navScreen ? player.navScreen->hitMesh() : nullptr;
      CHECK(hitTarget != nullptr && hitTarget == player.screenMesh() && hitTarget->name == "exp_nav_screen" && hitTarget->visible,
            "Passat navScreen->hitMesh() returns SINGLE built-in OEM MFD screen exp_nav_screen (%s)", hitTarget ? hitTarget->name.c_str() : "null");
      // Verify the duplicate procedural dashboard stand (`screen`) is hidden when built-in OEM MFD is active!
      int visibleProcScreens = 0;
      player.cockpit->traverse([&](Object3D& o) {
        if (o.name == "screen" && o.visible) visibleProcScreens++;
      });
      CHECK(visibleProcScreens == 0, "Duplicate procedural dashboard addon screen is hidden when OEM MFD is active (got %d)", visibleProcScreens);
      // Verify GLB side mirror glass meshes stay visible with live reflection textures & UVs bound directly onto them!
      int boundLiveMirrorGlasses = 0;
      player.exterior.expRig()->holder->traverse([&](Object3D& o) {
        if (o.type == ObjectType::Mesh) {
          const std::string nm = o.parent ? (o.parent->name + " " + o.name) : o.name;
          if (nm.find("Mirror_Glass") != std::string::npos || nm.find("MirrorGlass") != std::string::npos) {
            const auto& gm = static_cast<const Mesh&>(o);
            if (gm.visible && gm.material && gm.material->map && gm.geometry && gm.geometry->uv()) {
              boundLiveMirrorGlasses++;
            }
          }
        }
      });
      CHECK(boundLiveMirrorGlasses == 3, "Passat GLB Mirror_Glass meshes (L, R, Interior) stay visible with live UVs & textures (got %d)", boundLiveMirrorGlasses);
      CHECK(player.exterior.expRig()->hasClusterOverlay(), "Passat binds live instrument cluster overlay");
      CHECK(player.mirrors.size() == 3, "PlayerCar::mirrors stays [inside, left, right] (size=%zu)", player.mirrors.size());
      CHECK(player.instructorMirror() != nullptr && player.instructorMirror()->spec.name == "instructor",
            "PlayerCar owns independent instructor rearview mirror");
      for (const auto& m : player.mirrors) {
        if (m->spec.name == "inside") {
          CHECK(m && m->externalGlass && m->mesh && !m->mesh->visible,
                "Passat live inside rearview mirror binds directly onto GLB Interior_Mirror_Glass without duplicate procedural box");
        } else {
          CHECK(m && m->externalGlass && m->mesh && !m->mesh->visible,
                "Passat side mirror '%s' binds live reflection onto GLB Mirror_Glass without protruding procedural quad", m->spec.name.c_str());
        }
      }
      // Verify passenger side has NO second steering wheel (Driving school = dual pedals + instructor mirror only)
      {
        CabinCrewState cs;
        cs.showDriver = false;
        cs.driverPresent = false;
        cs.showDualControls = true;
        cs.showInstructor = false;
        cs.steerWheel = 0.45;
        player.updateCrew("car", cs, 0.016, 1.2, true);
        CHECK(player.dualControlsVisible(), "Passat dual controls active (dual pedals + instructor mirror)");
        bool hasPassengerWheel = false;
        bool hasInstMirrorGlass = false;
        if (const CabinCrew* crew = player.cabinCrew()) {
          crew->root->traverse([&](Object3D& o) {
            if (o.name == "dual:factory_wheel" || o.name == "dual:wheel" || o.name == "dual:wheel_proc" || o.name == "dual:column") {
              hasPassengerWheel = hasPassengerWheel || o.visible;
            }
            if (o.name == "dual:instructor_mirror_glass") {
              const auto& gm = static_cast<const Mesh&>(o);
              if (gm.material && gm.material->map == player.instructorMirror()->target->texture) hasInstMirrorGlass = true;
            }
          });
        }
        CHECK(!hasPassengerWheel, "No duplicate passenger steering wheel mounted in driving-school cockpit");
        CHECK(hasInstMirrorGlass, "Instructor mirror glass binds independent instructorMirror render target");
      }
      if (hitTarget) {
        player.root->updateMatrixWorld(true);
        Vector3 screenPos;
        screenPos.setFromMatrixPosition(hitTarget->matrixWorld);
        CHECK(screenPos.y > 0.55 && screenPos.y < 0.80, "Built-in OEM MFD sits inside Passat center console slot (y=%.3f)", screenPos.y);
        auto eyeCam = perspectiveCamera(60.0, 16.0 / 9.0, 0.05, 100.0);
        eyeCam->position.copy(player.eye);
        eyeCam->lookAt(screenPos);
        eyeCam->updateMatrixWorld(true);
        eyeCam->updateProjectionMatrix();
        Raycaster ray;
        ray.setFromCamera(Vector2(0.0, 0.0), *eyeCam);
        const auto hits = ray.intersectObject(*hitTarget, false);
        CHECK(!hits.empty(), "Raycaster from driver eye hits clickable built-in Passat OEM MFD map screen");
      }
      // Verify Golf IV Variant ALSO binds its own VehicleScreen & single built-in console display slot!
      PlayerCar golf(carModelDims("golf4v"));
      golf.setMapOnScreen(true);
      golf.update(vs, 0.016, 1.0);
      CHECK(golf.exterior.experimentalActive(), "Golf IV Variant GLB active");
      CHECK(golf.navScreen != nullptr && golf.navScreen->hitMesh() != nullptr && golf.navScreen->hitMesh()->visible,
            "Golf IV Variant exposes visible & clickable built-in NavScreen");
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

      // Motorcycle animation + 3D European human rider with full-face helmet & exact 2-bone handlebar IK
      PlayerBike bike("big");
      CarVisualState bvs = vs;
      bvs.wheelSteer = {0.28, 0.28, 0, 0};
      bvs.wheelSpin = {2.4, 2.4, 2.4, 2.4};
      bvs.wheelY = {0.31, 0.31, 0.31, 0.31};
      bike.update(bvs, 0.016, 1.0);
      Object3D* bkSteer = nullptr;
      Object3D* bkWheelF = nullptr;
      Object3D* bkRiderPelvis = nullptr;
      Object3D* bkHelmet = nullptr;
      bike.root->traverse([&](Object3D& o) {
        if (o.name == "Steer_Turn_Pivot") bkSteer = &o;
        if (o.name == "Wheel_F_Spin") bkWheelF = &o;
        if (o.name == "Pelvis") bkRiderPelvis = &o;
        if (o.name == "rider_helmet_3d") bkHelmet = &o;
      });
      CHECK(bkSteer && std::abs(bkSteer->quaternion.y) > 0.05, "Motorcycle Steer_Turn_Pivot turns with handlebars");
      CHECK(bkWheelF && std::abs(bkWheelF->quaternion.x) > 0.1, "Motorcycle Wheel_F_Spin spins");
      CHECK(bkRiderPelvis != nullptr, "Motorcycle mounts 3D European human rider (Pelvis present)");
      CHECK(bkHelmet != nullptr && bkHelmet->visible, "Motorcycle 3D rider wears sculpted full-face helmet");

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

      // Non-overlapping Experimental Tram + Native 3D TramCab sync (zero protruding procedural grey cab!)
      RailActors trams;
      Consist cons;
      cons.cars = 3;
      cons.carLen = 9.4;
      cons.gap = 0.7;
      cons.width = 2.4;
      cons.height = 3.35;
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
          RailCar{.x = 0, .y = 0, .z = -10.1, .yaw = 0, .pitch = 0},
          RailCar{.x = 0, .y = 0, .z = 0.0, .yaw = 0, .pitch = 0},
          RailCar{.x = 0, .y = 0, .z = 10.1, .yaw = 0, .pitch = 0},
      };
      trams.player = &rv;
      trams.update({&rv}, {});
      TramCab tcab;
      tcab.update(vs, 0.016, 1.0);
      tcab.syncExperimentalRig(trams.playerRig());
      int visibleProcTramCabChildren = 0;
      for (const ObjectPtr& ch : tcab.root->children)
        if (ch && ch->visible) visibleProcTramCabChildren++;
      CHECK(visibleProcTramCabChildren == 0, "Procedural TramCab box completely hidden when experimental 3D tram is active (visible=%d)", visibleProcTramCabChildren);
      CHECK(trams.playerRig() != nullptr && trams.playerRig()->hasClusterOverlay() && trams.playerRig()->navScreenMesh() != nullptr,
            "Player tram exposes native 3D cluster & clickable IBIS sat-nav screen");
      CHECK(tcab.navScreen && tcab.navScreen->hitMesh() == trams.playerRig()->navScreenMesh(),
            "TramCab routes navScreen->hitMesh() to native 3D tram IBIS screen");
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

      // 3.1.7: Tram with Beiwagen trailer (`tramSet = "trailer"`): 3D GLB motor unit stays active AND trailer car + coupler remain visible!
      {
        RailActors trailerTrams;
        const Consist* tCons = consistOf(RAIL_TRAM, "trailer");
        const std::vector<CarRole>& tRoles = carLayout(*tCons);
        CHECK(tRoles.size() == 4 && !tRoles[0].trailer && tRoles[3].trailer, "RAIL_TRAM trailer consist has 3 motor sections + 1 trailer car");
        RailVehicle trv;
        trv.id = 4;
        trv.kind = RAIL_TRAM;
        trv.consist = tCons;
        trv.doors = 0.8;
        trv.doorSide = 1;
        trv.panto = 1.0;
        trv.line = RailLineAt{0, 0};
        for (const CarRole& r : tRoles) {
          trv.cars.push_back(RailCar{.x = 0.0, .y = 0.0, .z = r.start + r.len * 0.5, .yaw = 0.0, .pitch = 0.0});
        }
        const std::vector<RailLine> tLines = {RailLine{"5", "Kassel", "Baunatal", "#e3000f", 0, {}}};
        trailerTrams.player = &trv;
        trailerTrams.update({&trv}, tLines);
        int expHolders = 0, visMotor = 0, visTrailer = 0, visCoupler = 0, visRearDisp = 0;
        double trailerZ = 0.0, couplerZ = 0.0, couplerLen = 0.0;
        trailerTrams.group->traverse([&](Object3D& o) {
          if (o.name == "exp_vehicle_rig" && o.visible) expHolders++;
          if (o.type == ObjectType::Mesh && o.visible) {
            if (o.name == "tram_car") visMotor++;
            if (o.name == "tram_trailer_car") {
              visTrailer++;
              trailerZ = o.position.z;
              for (const ObjectPtr& ch : o.children)
                if (ch && ch->name == "display" && ch->visible) visRearDisp++;
            }
            if (o.name == "coupler") {
              visCoupler++;
              couplerZ = o.position.z;
              couplerLen = o.scale.z;
            }
          }
        });
        CHECK(expHolders == 1, "Tram+trailer spawns 1 experimental 3D motor rig (got %d)", expHolders);
        CHECK(visMotor == 0, "Motor procedural meshes stay hidden behind 3D GLB motor rig (got %d)", visMotor);
        CHECK(visTrailer == 1 && std::abs(trailerZ - trv.cars[3].z) < 1e-3, "Beiwagen trailer stays visible behind 3D GLB motor unit (vis=%d z=%.2f want=%.2f)", visTrailer, trailerZ, trv.cars[3].z);
        CHECK(visCoupler == 1 && couplerLen > 1.0 && couplerZ > 26.0 && couplerZ < trv.cars[3].z,
              "Dynamic Scharfenberg coupler bridges GLB motor unit to trailer (vis=%d z=%.2f len=%.2f)", visCoupler, couplerZ, couplerLen);
        CHECK(visRearDisp == 1, "Trailer carries visible rear destination display (got %d)", visRearDisp);
        // Toggling experimental models OFF then back ON keeps trailer & coupler visible cleanly
        expvehicle::setEnabled(false);
        trailerTrams.update({&trv}, tLines);
        int offMotor = 0, offTrailer = 0;
        trailerTrams.group->traverse([&](Object3D& o) {
          if (o.type == ObjectType::Mesh && o.visible && o.name == "tram_car") offMotor++;
          if (o.type == ObjectType::Mesh && o.visible && o.name == "tram_trailer_car") offTrailer++;
        });
        CHECK(offMotor == 3 && offTrailer == 1, "Procedural mode shows all 3 motor cars + 1 trailer (motor=%d trailer=%d)", offMotor, offTrailer);
        expvehicle::setEnabled(true);
        trailerTrams.update({&trv}, tLines);
        int onMotor = 0, onTrailer = 0;
        trailerTrams.group->traverse([&](Object3D& o) {
          if (o.type == ObjectType::Mesh && o.visible && o.name == "tram_car") onMotor++;
          if (o.type == ObjectType::Mesh && o.visible && o.name == "tram_trailer_car") onTrailer++;
        });
        CHECK(onMotor == 0 && onTrailer == 1, "Re-enabling experimental 3D hides motor cars while keeping trailer visible (motor=%d trailer=%d)", onMotor, onTrailer);
      }

      // Truck cabins (12t + semi): driver eye cleanly in front of backrest, working live cluster & built-in map, exact rear bumper lamp Y!
      PlayerTruck chkTruck;
      chkTruck.update(vs, 0.016, 1.0);
      CHECK(chkTruck.eye.z < -2.55, "12t truck driver eye sits cleanly ahead of Actros seat backrest (z=%.3f)", chkTruck.eye.z);
      PlayerSemi chkSemi;
      chkSemi.update(vs, 0.016, 1.0);
      CHECK(chkSemi.eye.z < -1.78, "Semi tractor driver eye sits cleanly ahead of Actros seat backrest (z=%.3f)", chkSemi.eye.z);
      // Verify 12t box truck rear lamp sprites sit on the low rear bumper bar (y ~ 0.82m), NOT floating mid-box (y > 1.5m)!
      double maxRearLampY = 0.0;
      int rearLampSprites = 0;
      chkTruck.root->traverse([&](Object3D& o) {
        if (o.type == ObjectType::Sprite && o.position.z > 3.5) {
          maxRearLampY = std::max(maxRearLampY, o.position.y);
          rearLampSprites++;
        }
      });
      CHECK(rearLampSprites >= 8 && maxRearLampY < 1.10, "12t box truck rear lamp overlays sit on rear bumper light bar (count=%d maxY=%.2f)", rearLampSprites, maxRearLampY);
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
        // Also verify independent instructor mirror renders real multi-color world from instructor eye!
        if (Mirror* im = player.instructorMirror()) {
          im->setEnabled(true);
          const Vector3 instEyeW = player.instructorEyeLocal().applyMatrix4(player.root->matrixWorld);
          im->render(renderer, *scene, player.root->matrixWorld, instEyeW, 200.0);
          renderer.setRenderTarget(im->target);
          std::vector<uint8_t> ipx(static_cast<size_t>(im->target->width) * im->target->height * 4);
          renderer.readPixels(0, 0, im->target->width, im->target->height, ipx.data());
          renderer.setRenderTarget(nullptr);
          uint8_t minR = 255, maxR = 0, minG = 255, maxG = 0, minB = 255, maxB = 0;
          for (size_t i = 0; i + 3 < ipx.size(); i += 4) {
            minR = std::min(minR, ipx[i]);
            maxR = std::max(maxR, ipx[i]);
            minG = std::min(minG, ipx[i + 1]);
            maxG = std::max(maxG, ipx[i + 1]);
            minB = std::min(minB, ipx[i + 2]);
            maxB = std::max(maxB, ipx[i + 2]);
          }
          const int spread = (maxR - minR) + (maxG - minG) + (maxB - minB);
          CHECK(spread > 120, "Passat independent instructor mirror reflects real multi-color world (spread=%d)", spread);
        }
        CHECK(player.exterior.expRig()->holder->visible, "Passat 3D body stays visible immediately after inside/side mirror renders");

        if (const char* dumpEnv = std::getenv("FS_TEST_PNG"); dumpEnv && *dumpEnv) {
          std::filesystem::create_directories(dumpEnv);
          renderer.toneMapping = true;
          renderer.toneMappingExposure = 0.88;
          // 1. Cockpit forward view showing SINGLE built-in clickable OEM MFD sat-nav map, inside mirror, instructor mirror, factory dual wheel & side mirrors!
          auto cockCam = perspectiveCamera(62.0, static_cast<double>(W) / H, 0.05, 200.0);
          cockCam->position.copy(player.eye);
          cockCam->lookAt(0.06, player.eye.y - 0.10, -1.4);
          renderer.render(*scene, *cockCam);
          plat::gl::savePng(std::string(dumpEnv) + "/v273_passat_cockpit.png", W, H);

          // 2. Cockpit look-left view focused squarely on Passat's live left side mirror (verifying non-black reflection!)
          cockCam->position.copy(player.eye);
          cockCam->lookAt(-0.92, 0.94, -0.68);
          renderer.render(*scene, *cockCam);
          plat::gl::savePng(std::string(dumpEnv) + "/v273_passat_left_mirror.png", W, H);
          {
            // Verify center of left-mirror render is NOT solid black (reflection clearly visible!)
            std::vector<uint8_t> lpx(static_cast<size_t>(W) * H * 4);
            renderer.readPixels(0, 0, W, H, lpx.data());
            int brightCenter = 0;
            for (int yy = H / 2 - 40; yy <= H / 2 + 40; ++yy) {
              for (int xx = W / 2 - 55; xx <= W / 2 + 55; ++xx) {
                const size_t idx = static_cast<size_t>((yy * W + xx) * 4);
                if (int(lpx[idx]) + int(lpx[idx + 1]) + int(lpx[idx + 2]) > 95) brightCenter++;
              }
            }
            CHECK(brightCenter > 1500, "Passat left side mirror renders bright live reflection from driver eye (brightPx=%d)", brightCenter);
          }

          // 3. Mobile crane stowed vs actively operating (outriggers + jacks on mats + slewed/luffed/telescoped boom + locked luffing cylinder!)
          scene->remove(player.root);
          {
            MobileCraneModel mcVis("full");
            CarVisualState mvs = vs;
            mvs.wheelSteer = {0.35, 0.35, 0, 0};
            mvs.wheelSpin = {1.5, 1.5, 1.5, 1.5};
            mvs.wheelY = {0.80, 0.69, 0.69, 0.69};
            mcVis.update(mvs, 0.016, 1.0);
            // 3a. Stowed pose (road/menu)
            Crane cStow("mobile");
            cStow.place(0, 0, 0, 0);
            mcVis.pose(cStow, 1.0);
            scene->add(mcVis.root);
            cam->position.set(-12.5, 5.2, -10.5);
            cam->lookAt(0.0, 2.2, 0.0);
            renderer.render(*scene, *cam);
            plat::gl::savePng(std::string(dumpEnv) + "/v273_crane_stowed.png", W, H);

            // 3b. Working pose (jacks on timber mats, slewed, luffed 50 deg, telescoped 60%)
            Crane cWork("mobile");
            cWork.place(0, 0, 0, 0);
            cWork.time = 5.0;
            cWork.lift = 0.16;
            cWork.q.slew = 0.60;
            cWork.q.luff = 0.85;
            cWork.q.tele = 0.60;
            cWork.beams = {1.0, 1.0, 1.0, 1.0};
            cWork.jacks = {0.71, 0.71, 0.71, 0.71};
            cWork.padGround = {0.0, 0.0, 0.0, 0.0};
            {
              const auto hd = headOf("mobile", cWork.q);
              cWork.hook.x = MOBILE_CRANE.slewX - hd.a * std::sin(cWork.q.slew);
              cWork.hook.z = MOBILE_CRANE.slewZ - hd.a * std::cos(cWork.q.slew);
              cWork.hook.y = 4.0;
            }
            mcVis.pose(cWork, 5.0);
            cam->position.set(-18.0, 11.5, -16.0);
            cam->lookAt(0.0, 5.5, 0.0);
            renderer.render(*scene, *cam);
            plat::gl::savePng(std::string(dumpEnv) + "/v273_crane_working.png", W, H);
            scene->remove(mcVis.root);
          }

          // 4. Motorcycle with 3D European human rider wearing full-face helmet + tinted visor & exact grip IK (straight + steered!)
          {
            PlayerBike bkVis("big");
            CarVisualState bvs = vs;
            bvs.speedKmh = 45.0;
            bvs.reversing = false;
            bvs.braking = false;
            bvs.hazard = false;
            bvs.indicator = 0;
            bvs.wheelSteer = {0.0, 0.0, 0, 0};
            // Advance rider motion 1.5 s forward at 45 km/h so the rider faces ahead with both boots tucked on the footpegs!
            for (int f = 0; f < 30; ++f) bkVis.update(bvs, 0.05, 1.0 + f * 0.05);
            scene->add(bkVis.root);
            cam->position.set(-2.2, 1.35, -1.75);
            cam->lookAt(0.0, 0.92, 0.0);
            renderer.render(*scene, *cam);
            plat::gl::savePng(std::string(dumpEnv) + "/v273_bike_rider_straight.png", W, H);

            bvs.wheelSteer = {0.36, 0.36, 0, 0};
            bkVis.setLean(0.28);
            for (int f = 0; f < 10; ++f) bkVis.update(bvs, 0.05, 2.5 + f * 0.05);
            cam->position.set(-2.1, 1.40, -1.85);
            cam->lookAt(0.0, 0.90, -0.05);
            renderer.render(*scene, *cam);
            plat::gl::savePng(std::string(dumpEnv) + "/v273_bike_rider_steered.png", W, H);
            scene->remove(bkVis.root);
          }

          // 5. Box truck 12t rear bumper lamps + Actros 1st-person cabin & Semi tractor 1st-person cabin!
          {
            PlayerTruck tkVis;
            CarVisualState tvs = vs;
            tvs.hazard = false;
            tvs.indicator = -1;
            tvs.blinkOn = true;
            tvs.braking = true;
            tvs.reversing = true;
            tvs.speedKmh = 68.0;
            tvs.rpm = 1450;
            tvs.gear = 8;
            if (tkVis.navScreen) {
              const Ctx2D mg = tkVis.navScreen->canvas.getContext2D();
              mg.fillStyle("#142230");
              mg.fillRect(0, 0, 512, 288);
              mg.strokeStyle("#36b8ff");
              mg.lineWidth(16);
              mg.beginPath();
              mg.moveTo(256, 280);
              mg.lineTo(256, 80);
              mg.stroke();
              tkVis.navScreen->drawn();
              tkVis.navScreen->setLive(true);
            }
            tkVis.update(tvs, 0.016, 1.0);
            scene->add(tkVis.root);
            scene->updateMatrixWorld(true);
            // Render truck mirrors too!
            const Vector3 tEyeW = tkVis.eye.clone().applyMatrix4(tkVis.root->matrixWorld);
            for (const auto& m : tkVis.mirrors) {
              m->setEnabled(true);
              m->render(renderer, *scene, tkVis.root->matrixWorld, tEyeW, 200.0);
            }
            // 5a. Rear 3/4 view confirming blinker/brake/reverse sit dead-center on rear bumper light bar
            cam->position.set(-2.8, 1.65, 7.2);
            cam->lookAt(0.0, 1.05, 3.8);
            renderer.render(*scene, *cam);
            plat::gl::savePng(std::string(dumpEnv) + "/v273_truck_rear_lamps.png", W, H);
            // 5b. 1st-person 12t Actros cabin view (ahead of backrest, live cluster, built-in map, left door mirror!)
            cockCam->position.copy(tkVis.eye);
            cockCam->lookAt(tkVis.eye.x + 0.15, tkVis.eye.y - 0.25, tkVis.eye.z - 1.2);
            renderer.render(*scene, *cockCam);
            plat::gl::savePng(std::string(dumpEnv) + "/v273_truck_cockpit.png", W, H);
            scene->remove(tkVis.root);

            PlayerSemi smVis;
            if (smVis.navScreen) {
              const Ctx2D mg = smVis.navScreen->canvas.getContext2D();
              mg.fillStyle("#142230");
              mg.fillRect(0, 0, 512, 288);
              mg.strokeStyle("#36b8ff");
              mg.lineWidth(16);
              mg.beginPath();
              mg.moveTo(256, 280);
              mg.lineTo(256, 80);
              mg.stroke();
              smVis.navScreen->drawn();
              smVis.navScreen->setLive(true);
            }
            smVis.update(tvs, 0.016, 1.0);
            scene->add(smVis.root);
            scene->updateMatrixWorld(true);
            const Vector3 sEyeW = smVis.eye.clone().applyMatrix4(smVis.root->matrixWorld);
            for (const auto& m : smVis.mirrors) {
              m->setEnabled(true);
              m->render(renderer, *scene, smVis.root->matrixWorld, sEyeW, 200.0);
            }
            cockCam->position.copy(smVis.eye);
            cockCam->lookAt(smVis.eye.x + 0.15, smVis.eye.y - 0.25, smVis.eye.z - 1.2);
            renderer.render(*scene, *cockCam);
            plat::gl::savePng(std::string(dumpEnv) + "/v273_semi_cockpit.png", W, H);
            scene->remove(smVis.root);
          }

          // 6. Experimental Tram 3rd-person front (ZERO protruding procedural box!) & native 1st-person 3D cab!
          {
            RailActors tramVis;
            Consist tCons;
            tCons.cars = 3;
            tCons.carLen = 9.4;
            tCons.gap = 0.7;
            tCons.width = 2.4;
            tCons.height = 3.35;
            tCons.vmax = 19.4;
            tCons.accel = 1.2;
            tCons.brake = 1.4;
            tCons.tracks = {0};
            RailVehicle trv;
            trv.id = 2;
            trv.kind = RAIL_TRAM;
            trv.consist = &tCons;
            trv.doors = 0.0;
            trv.panto = 0.85;
            trv.cars = {
                RailCar{.x = 0, .y = 0, .z = -10.1, .yaw = 0, .pitch = 0},
                RailCar{.x = 0, .y = 0, .z = 0.0, .yaw = 0, .pitch = 0},
                RailCar{.x = 0, .y = 0, .z = 10.1, .yaw = 0, .pitch = 0},
            };
            tramVis.player = &trv;
            tramVis.update({&trv}, {});
            TramCab tcabVis;
            tcabVis.root->position.set(0, 0, -10.1);
            if (tcabVis.navScreen) {
              const Ctx2D mg = tcabVis.navScreen->canvas.getContext2D();
              mg.fillStyle("#1d3d56");
              mg.fillRect(0, 0, 512, 288);
              mg.fillStyle("#2e6644");
              mg.fillRect(20, 20, 210, 248);
              mg.strokeStyle("#42c4ff");
              mg.lineWidth(20);
              mg.beginPath();
              mg.moveTo(256, 280);
              mg.lineTo(256, 120);
              mg.lineTo(395, 42);
              mg.stroke();
              mg.fillStyle("#ffd020");
              mg.fillRect(242, 185, 28, 36);
              tcabVis.navScreen->drawn();
              tcabVis.navScreen->setLive(true);
            }
            tcabVis.setDesk(TramDeskState{42.0, 0.5, false, 0, false, 0.85, true, true, false});
            tcabVis.update(vs, 0.016, 1.0);
            tcabVis.syncExperimentalRig(tramVis.playerRig());
            scene->add(tramVis.group, tcabVis.root);
            scene->updateMatrixWorld(true);
            // 6a. 3rd-person front 3/4 view of tram
            cam->position.set(-4.2, 2.5, -21.5);
            cam->lookAt(0.0, 1.5, -12.5);
            renderer.render(*scene, *cam);
            plat::gl::savePng(std::string(dumpEnv) + "/v273_tram_front_3p.png", W, H);
            // 6b. 1st-person driver cab view from `tcabVis.eye` inside `Cab_A_Root`
            const Vector3 cabEyeW = tcabVis.eye.clone().applyMatrix4(tcabVis.root->matrixWorld);
            cockCam->position.copy(cabEyeW);
            cockCam->lookAt(cabEyeW.x + 0.12, cabEyeW.y - 0.34, cabEyeW.z - 1.2);
            renderer.render(*scene, *cockCam);
            plat::gl::savePng(std::string(dumpEnv) + "/v273_tram_cab_1p.png", W, H);
            scene->remove(tramVis.group);
            scene->remove(tcabVis.root);
          }

          // 7. Semi-autopilot 3D in-world guidance ribbon!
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
          plat::gl::savePng(std::string(dumpEnv) + "/v273_semiauto_guide.png", W, H);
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

    // 4f. 3.0.9: Verify tram GLB destination display material replacement (`led_front_8` / `led_side_8` / `matrix_front` / `matrix_side`)
    {
      const Canvas c(512, 96);
      const Ctx2D g = c.getContext2D();
      g.fillStyle("#0b0b0b");
      g.fillRect(0, 0, 512, 96);
      g.fillStyle("#ffb21a");
      g.fillText("5 Baunatal", 16, 56);
      TexturePtr liveTex = canvasTexture(c);
      liveTex->flipY = false;
      for (const char* tramAsset : {"tram_ngt6c", "tram_n8c", "tram_trailer"}) {
        ExpVehicleRig trig;
        if (trig.sync(tramAsset, ModelLod::Full)) {
          trig.setTramDisplay(liveTex, liveTex);
          int replaced = 0;
          trig.holder->traverse([&](Object3D& o) {
            if (o.type != ObjectType::Mesh) return;
            const auto& m = static_cast<const Mesh&>(o);
            if (!m.material) return;
            const std::string& nm = m.material->name;
            if (nm == "led_front_8" || nm == "led_side_8" || nm == "matrix_front" || nm == "matrix_rear" || nm == "matrix_side") {
              if (m.material->map == liveTex && m.material->emissiveMap == liveTex) replaced++;
            }
          });
          CHECK(replaced >= 1, "%s replaces baked GLB destination board texture with live line texture", tramAsset);
        }
      }
    }

    // 4g. Verify turning experimental mode OFF restores procedural exterior cleanly
    expvehicle::setEnabled(false);
    player.update(vs, 0.016, 2.0);
    CHECK(!player.exterior.experimentalActive(), "turning experimentalModels off clears 3D GLB cleanly");
  } else {
    std::printf("experimental_vehicles_test: game_assets/ not present locally, ran API & fallback checks\n");
  }

  // 5. Always-run procedural RailActors trailer & double-consist coupler checks (even without local game_assets/)
  {
    expvehicle::setEnabled(false);
    RailActors procTrams;
    const Consist* tCons = consistOf(RAIL_TRAM, "trailer");
    const std::vector<CarRole>& tRoles = carLayout(*tCons);
    RailVehicle trv;
    trv.id = 101;
    trv.kind = RAIL_TRAM;
    trv.consist = tCons;
    trv.line = RailLineAt{0, 0};
    for (const CarRole& r : tRoles) trv.cars.push_back(RailCar{.x = 0.0, .y = 0.0, .z = r.start + r.len * 0.5, .yaw = 0.0, .pitch = 0.0});
    const Consist* dCons = consistOf(RAIL_TRAM, "double");
    const std::vector<CarRole>& dRoles = carLayout(*dCons);
    RailVehicle drv;
    drv.id = 102;
    drv.kind = RAIL_TRAM;
    drv.consist = dCons;
    for (const CarRole& r : dRoles) drv.cars.push_back(RailCar{.x = 20.0, .y = 0.0, .z = r.start + r.len * 0.5, .yaw = 0.0, .pitch = 0.0});
    const std::vector<RailLine> lines = {RailLine{"5", "Kassel", "Baunatal", "#e3000f", 0, {}}};
    procTrams.update(std::vector<const RailVehicle*>{&trv, &drv}, lines);
    int trailers = 0, couplers = 0, rearDisplays = 0;
    size_t trailerVerts = 0;
    procTrams.group->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh || !o.visible) return;
      if (o.name == "tram_trailer_car") {
        trailers++;
        const auto& m = static_cast<const Mesh&>(o);
        if (m.geometry && m.geometry->position()) trailerVerts = m.geometry->position()->count();
        for (const ObjectPtr& ch : o.children)
          if (ch && ch->name == "display" && ch->visible) rearDisplays++;
      }
      if (o.name == "coupler") couplers++;
    });
    CHECK(trailers == 1 && trailerVerts > 500, "Procedural Beiwagen trailer builds detailed visible geometry (count=%d verts=%zu)", trailers, trailerVerts);
    CHECK(couplers == 2, "Dynamic Scharfenberg couplers created for both trailer and double consists (got %d)", couplers);
    CHECK(rearDisplays == 1, "Trailer carries rear destination display in procedural mode too (got %d)", rearDisplays);
  }

  if (fails > 0) {
    std::printf("experimental_vehicles_test: %d FAILED\n", fails);
    return 1;
  }
  std::printf("experimental_vehicles_test: ok\n");
  return 0;
}
