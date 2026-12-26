// LINK: game sim render i18n audio input engine world core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Verification for vehicle visual & license-plate fixes:
 *  1. Rear/front license plates are bright opaque MeshBasicMaterial (no PBR grey film / translucent
 *     overlapping quad or z-fight) on both plain cars and the Passat 3BG GLB.
 *  2. Windscreen raindrops drain strictly downward at standstill (uFlow x=0, positive downward gravity)
 *     and never drift sideways from crosswind at 0 km/h.
 *  3. Driver/instructor/examiner shins and shoes stay above cabinFloorY + 0.03 m across all classes
 *     (procedural and GLB humans).
 *  4. Anatomical C-grip driver hands: GLB assets are baseline JPEG SOF0 / PNG, 0 Draco, <= 3.45 MiB;
 *     wrist IK lands the hand grip center within 2.5 cm of the steering-wheel rim.
 *  5. Live license plate editor: normalization, German formatting, 3D raycast hit-test, settings
 *     persistence (byte-compatible default), and live front/rear texture regeneration.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/renderer.h"
#include "game/settings.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/json.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/actors.h"
#include "render/cabincrew.h"
#include "render/car.h"
#include "render/carshapes.h"
#include "render/crane.h"
#include "render/expvehicle.h"
#include "render/fleet.h"
#include "render/forklift.h"
#include "render/plate_editor.h"
#include "render/semitruck.h"
#include "engine/skinmat.h"
#include "render/truck.h"
#include "render/vehiclestream.h"
#include "render/windscreen.h"
#include "physics/crane.h"
#include "physics/forklift.h"
#include "sim/vehicle/carmodels.h"
#include "sim/vehicle/fleet.h"

using namespace fs;

namespace {

int fails = 0;
#define CHECK(cond, ...)                         \
  do {                                           \
    if (!(cond)) {                               \
      std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
      std::printf(__VA_ARGS__);                  \
      std::printf("\n");                         \
      fails++;                                   \
    }                                            \
  } while (0)

std::string assetsDir() {
  for (const char* p : {"/home/user/Documents/driving-simulator.blend/docs/game_assets", "../driving-simulator.blend/docs/game_assets"}) {
    if (std::filesystem::is_directory(p)) return p;
  }
  return "";
}

std::vector<uint8_t> readBytes(const std::string& path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return {};
  const auto sz = f.tellg();
  if (sz <= 0) return {};
  std::vector<uint8_t> b(static_cast<size_t>(sz));
  f.seekg(0);
  f.read(reinterpret_cast<char*>(b.data()), sz);
  return b;
}

uint32_t u32le(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void testPlateBrightness() {
  const int W = 640, H = 360;
  if (!plat::gl::createContext("vehicle_visuals_plate_crew_test", W, H)) {
    std::printf("SKIP: no OpenGL ES context\n");
    std::exit(0);
  }
  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  auto scene = make<Scene>();
  scene->background = Color(0x808080);
  scene->add(hemisphereLight(Color(0xffffff), Color(0x444444), 1.0));
  auto cam = perspectiveCamera(60, static_cast<double>(W) / H, 0.08, 4500);

  const std::string assets = assetsDir();
  if (assets.empty()) {
    std::printf("SKIP: local game_assets absent; skipping GLB plate brightness test\n");
    return;
  }
  expvehicle::setEnabled(true);
  VehicleStream::get().setLocalDir(assets);

  PlayerCar car(carModelDims("passat3bg"));
  CarVisualState vs;
  vs.wheelSteer = {0, 0, 0, 0};
  vs.wheelSpin = {0, 0, 0, 0};
  vs.wheelY = {0.32, 0.32, 0.32, 0.32};
  car.update(vs, 0.016, 1.0);
  scene->add(car.root);
  car.root->position.set(0, 0, 0);
  car.root->updateMatrixWorld(true);
  CHECK(car.exterior.experimentalActive(), "Passat GLB active");

  int plateMeshes = 0;
  bool plateBasic = true, plateOpaque = true, plateNotDetailed = true, hasMap = true;
  car.exterior.expRig()->holder->traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh || !o.visible) return;
    Mesh& m = static_cast<Mesh&>(o);
    if (!m.material || !plate::detail::isPlateMaterialNameLower(plate::detail::lowerAscii(m.material->name))) return;
    plateMeshes++;
    plateBasic = plateBasic && m.material->type == MaterialType::Basic;
    plateOpaque = plateOpaque && !m.material->transparent && std::fabs(m.material->opacity - 1.0) < 1e-6 && m.material->depthWrite;
    plateNotDetailed = plateNotDetailed && !skinmat::isDetailed(*m.material);
    hasMap = hasMap && m.material->map != nullptr;
  });
  CHECK(plateMeshes >= 2, "Passat has front and rear license plate meshes (%d)", plateMeshes);
  CHECK(plateBasic, "GLB license plate material must be clean MeshBasicMaterial (no PBR grey film)");
  CHECK(plateOpaque, "GLB license plate material must be opaque with depthWrite");
  CHECK(plateNotDetailed, "GLB license plate material must not use skinmat fspbr patch");
  CHECK(hasMap, "GLB license plate material has crisp texture");

  // Rear plate world center from the GLB node group; render from behind and verify bright white background.
  Vector3 platePos;
  bool foundRear = false;
  car.exterior.expRig()->holder->traverse([&](Object3D& o) {
    if (foundRear) return;
    if (o.name == "Merged_Rear_License_Plate_Pivot" || o.name == "Rear_License_Plate_Pivot") {
      o.getWorldPosition(platePos);
      foundRear = true;
    }
  });
  if (!foundRear) {
    car.exterior.expRig()->holder->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh || foundRear) return;
      Mesh& m = static_cast<Mesh&>(o);
      if (!m.material || !m.geometry || !plate::detail::isPlateMaterialNameLower(plate::detail::lowerAscii(m.material->name))) return;
      std::string ctx = plate::detail::lowerAscii(o.name);
      if (o.parent) ctx += " " + plate::detail::lowerAscii(o.parent->name);
      if (ctx.find("rear") == std::string::npos) return;
      if (!m.geometry->boundingBox) m.geometry->computeBoundingBox();
      if (!m.geometry->boundingBox) return;
      const Box3& bb = *m.geometry->boundingBox;
      Vector3 c((bb.min.x + bb.max.x) * 0.5, (bb.min.y + bb.max.y) * 0.5, (bb.min.z + bb.max.z) * 0.5);
      c.applyMatrix4(m.matrixWorld);
      platePos.copy(c);
      foundRear = true;
    });
  }
  CHECK(foundRear, "Passat merged rear plate mesh found");
  cam->position.set(platePos.x, platePos.y, platePos.z + 1.15);
  cam->lookAt(platePos);
  cam->updateMatrixWorld();
  cam->updateProjectionMatrix();
  renderer.render(*scene, *cam);
  std::vector<uint8_t> px(W * H * 4);
  renderer.readPixels(0, 0, W, H, px.data());
  int bright = 0, maxLum = 0;
  for (size_t i = 0; i < px.size(); i += 4) {
    const int lum = (px[i] + px[i + 1] + px[i + 2]) / 3;
    maxLum = std::max(maxLum, lum);
    if (lum > 180) bright++;
  }
  CHECK(maxLum > 200, "Passat rear plate renders bright white (max %d)", maxLum);
  CHECK(bright > 300, "Passat rear plate has large bright white area (%d px)", bright);

  // Raycast from behind at the plate center: nearest visible hit must be the plate itself (no film quad).
  {
    Raycaster ray(Vector3(platePos.x, platePos.y, platePos.z + 1.0), Vector3(0, 0, -1), 0, 5);
    std::vector<Intersection> all = ray.intersectObject(*car.exterior.expRig()->holder, true);
    std::sort(all.begin(), all.end(), [](const Intersection& a, const Intersection& b) { return a.distance < b.distance; });
    const Intersection* first = nullptr;
    for (const auto& h : all) {
      if (h.object && h.object->type == ObjectType::Mesh) {
        auto& m = static_cast<Mesh&>(*h.object);
        if (m.visible && m.material && !m.material->transparent && m.material->opacity > 0.5) {
          first = &h;
          break;
        }
      }
    }
    CHECK(first != nullptr, "ray from behind hits Passat rear plate");
    if (first) {
      auto& m = static_cast<Mesh&>(*first->object);
      CHECK(plate::detail::isPlateMaterialNameLower(plate::detail::lowerAscii(m.material->name)),
            "first opaque hit is license plate, got %s (%s)", m.material->name.c_str(), first->object->name.c_str());
    }
  }
  scene->remove(car.root);

  // Plain car plate brightness and no translucent covering quad.
  {
    CarExteriorOptions opts;
    opts.plate = "KS FS 2026";
    CarExterior plain(0x3060c0, opts);
    scene->add(plain.group);
    plain.group->updateMatrixWorld(true);
    const Vector3 pp(0, 0.66, plain.shell.zRear + 0.012);
    cam->position.set(0, 0.66, plain.shell.zRear + 1.15);
    cam->lookAt(pp);
    cam->updateMatrixWorld();
    renderer.render(*scene, *cam);
    renderer.readPixels(0, 0, W, H, px.data());
    int maxLum2 = 0;
    for (size_t i = 0; i < px.size(); i += 4) maxLum2 = std::max(maxLum2, (px[i] + px[i + 1] + px[i + 2]) / 3);
    CHECK(maxLum2 > 200, "Plain car rear plate renders bright white (max %d)", maxLum2);
    scene->remove(plain.group);
  }
}

void testWindscreenFlow() {
  expvehicle::setEnabled(false);
  PlayerCar car;
  car.setDetail(true);
  car.root->updateMatrixWorld(true);
  WindscreenView view;
  WindscreenFrame f;
  f.model = &car;
  f.detail = true;
  f.cockpit = true;
  f.dt = 0.05;
  f.rain = 0.9;
  f.snow = 0.0;
  f.temperature = 10.0;
  f.roadWet = 0.8;
  f.windX = 8.0;  // strong crosswind, must NOT move drops sideways at 0 km/h
  f.windZ = 0.0;
  f.light = 1.0;
  view.frame(f);
  CHECK(view.screen != nullptr, "Windscreen attached to PlayerCar");
  auto& u = view.glassMesh()->material->uniforms;
  CHECK(u.count("uFlow") && u.count("uRun") && u.count("uGravity"), "windscreen flow uniforms present");
  double grav1 = 0, grav2 = 0;
  for (int i = 0; i < 6; i++) view.frame(f);
  if (u.count("uFlow") && u.count("uRun") && u.count("uGravity")) {
    const Vector2 flow = std::get<Vector2>(u["uFlow"]->value);
    CHECK(std::fabs(flow.x) < 1e-9, "uFlow.x == 0 at 0 km/h even with crosswind (got %.4f)", flow.x);
    CHECK(std::fabs(flow.y) < 1e-9, "uFlow.y == 0 at 0 km/h (got %.4f)", flow.y);
    CHECK(std::get<double>(u["uRun"]->value) < 1e-9, "uRun == 0 at 0 km/h");
    grav1 = std::get<double>(u["uGravity"]->value);
    CHECK(grav1 > 0.01, "downward gravity drainage offset advances at standstill (%.4f)", grav1);
    view.frame(f);
    grav2 = std::get<double>(u["uGravity"]->value);
    CHECK(grav2 > grav1, "gravity offset keeps increasing while parked (%.4f -> %.4f)", grav1, grav2);
  }
  const std::string& frag = view.glassMesh()->material->fragmentShader;
  CHECK(frag.find("uGravity") != std::string::npos, "windscreen shader consumes gravity uniform");
  // Move vehicle forward (-Z) at 30 m/s: running drops engage and flow upward/advected along uFlow.
  for (int i = 0; i < 4; i++) {
    car.root->position.z -= 30.0 * f.dt;
    car.root->updateMatrixWorld(true);
    view.frame(f);
  }
  if (u.count("uFlow") && u.count("uRun")) {
    CHECK(std::get<double>(u["uRun"]->value) > 0.2, "uRun engages at highway speed (%.3f)", std::get<double>(u["uRun"]->value));
    const Vector2 flowHigh = std::get<Vector2>(u["uFlow"]->value);
    CHECK(flowHigh.y > 0.0, "high-speed flow advects drops upward (%.4f)", flowHigh.y);
  }
  view.dispose();
}

void testCockpitDualControlsNoSecondWheel() {
  // LIVE-10a: driving-school cars have dual pedals + instructor mirror only — no passenger steering wheel.
  CabinLayout base = cabinLayoutFor("car", Vector3(-0.36, 1.2, 0.2), true);
  const CabinLayout layout = cabinLayoutWithSteering(base, Vector3(-0.36, 0.867, -0.382), 0.185, -0.36);
  CabinCrewState st;
  st.showDriver = true;
  st.driverPresent = true;
  st.showDualControls = true;
  st.showInstructor = true;
  st.showExaminer = false;
  st.automatic = true;
  st.gear = 1;
  st.seatbelt = true;
  st.steerWheel = -0.35;
  CabinCrew crew(layout);
  crew.update(st, 0.016, 1.0);
  crew.update(st, 0.016, 1.2);
  crew.root->updateMatrixWorld(true);
  CHECK(crew.dualControlsVisible(), "dual controls visible (pedals + instructor mirror)");
  int passengerWheels = 0;
  int dualPedalMeshes = 0;
  int instMirror = 0;
  Object3D* dualRoot = crew.root->getObjectByName("fahrschule:dualControls");
  crew.root->traverse([&](Object3D& o) {
    if (!o.visible) return;
    if (o.name == "dual:wheel" || o.name == "dual:wheel_proc" || o.name == "dual:column" || o.name == "dual:factory_wheel") passengerWheels++;
    if (o.name == "dual:instructor_mirror") instMirror++;
  });
  if (dualRoot) {
    dualRoot->traverse([&](Object3D& o) {
      if (!o.visible || o.type != ObjectType::Mesh) return;
      for (const Object3D* p = &o; p; p = p->parent) {
        if (p->name == "dual:instructor_mirror") return;
        if (p == dualRoot) { dualPedalMeshes++; break; }
      }
    });
  }
  CHECK(passengerWheels == 0, "no duplicate passenger steering wheel in cabin (found %d)", passengerWheels);
  CHECK(dualPedalMeshes >= 5, "instructor dual pedals present (%d meshes)", dualPedalMeshes);
  CHECK(instMirror >= 1, "instructor mirror present (%d)", instMirror);
  // Automatic gearbox shift must keep driver's right hand on the wheel rim (no drop to manual shifter).
  Object3D* drv = crew.root->getObjectByName("crew:driver");
  Object3D* rightHand = nullptr;
  if (drv) {
    drv->traverse([&](Object3D& o) {
      if (o.name == "anatomicalDriverHand" && o.parent && o.parent->name.find("_R") != std::string::npos) rightHand = &o;
    });
  }
  if (rightHand) {
    const Matrix4 invRoot = crew.root->matrixWorld.clone().invert();
    const Vector3 gripLocal(-0.023, -0.339, 0.001);
    Vector3 wp = gripLocal;
    wp.applyMatrix4(rightHand->parent->matrixWorld);
    wp.applyMatrix4(invRoot);
    // Must remain near the steering wheel rim (hub z ~ -0.382, y ~ 0.867+~0.13, within ~0.35 m of hub in y/z).
    const Vector3 hub(layout.wheelHub.x, layout.wheelHub.y, layout.wheelHub.z);
    const double distHub = wp.distanceTo(hub);
    CHECK(distHub < layout.wheelRadius + 0.16, "automatic shift keeps right hand on wheel rim (dist hub %.3f)", distHub);
  }
  // Instructor hands rest on lap/thighs, far from steering wheel hub.
  Object3D* inst = crew.root->getObjectByName("crew:instructor");
  if (inst) {
    const Matrix4 invRoot = crew.root->matrixWorld.clone().invert();
    inst->traverse([&](Object3D& o) {
      if (o.name == "anatomicalDriverHand" && o.parent && o.parent->name.find("Forearm_") != std::string::npos) {
        const bool isLeft = o.parent->name.find("_L") != std::string::npos;
        const Vector3 gripLocal(isLeft ? 0.023 : -0.023, -0.339, 0.001);
        Vector3 wp = gripLocal;
        wp.applyMatrix4(o.parent->matrixWorld);
        wp.applyMatrix4(invRoot);
        const double dWheel = std::fabs(wp.x - layout.wheelHub.x);
        CHECK(dWheel > layout.wheelRadius * 1.5, "instructor hand stays away from driver steering wheel (dx=%.3f)", dWheel);
        CHECK(wp.z > layout.wheelHub.z + 0.25, "instructor hand rests near lap, not at wheel plane (z=%.3f vs hub %.3f)", wp.z, layout.wheelHub.z);
      }
    });
  }
}

void testTrafficAllStylesUseGLB() {
  // LIVE-03: every AI traffic vehicle class/style maps to a real GLB fleet asset when available.
  expvehicle::setEnabled(true);
  for (int style = 0; style < 3; style++) {
    for (int64_t id = 1; id <= 50; id += 7) {
      const std::string asset = trafficCarAssetIdFor(style, id);
      CHECK(!asset.empty(), "generic traffic style %d id %lld resolves real GLB asset", style, static_cast<long long>(id));
      CHECK(findCarModel(asset) != nullptr, "resolved asset '%s' is a real catalog car", asset.c_str());
    }
  }
  for (size_t i = 0; i < carModels().size(); i++) {
    if (carModels()[i].traffic <= 0) continue;
    const std::string asset = trafficCarAssetIdFor(CAR_MODEL_STYLE + static_cast<int>(i), static_cast<int64_t>(i + 1));
    CHECK(asset == VehicleStream::carAssetId(carModels()[i].id), "catalog traffic %s maps to its GLB (%s)", carModels()[i].id.c_str(), asset.c_str());
  }
  const std::string assets = assetsDir();
  if (assets.empty()) {
    std::printf("SKIP: local game_assets absent; skipping traffic GLB integration check\n");
    expvehicle::setEnabled(false);
    return;
  }
  VehicleStream::get().setLocalDir(assets);
  static const int styles[] = {0, 1, 2, CAR_MODEL_STYLE + carModelIndex("kastenwagen"), CAR_MODEL_STYLE + carModelIndex("e39"),
                               CAR_MODEL_STYLE + carModelIndex("golf4"), CAR_MODEL_STYLE + carModelIndex("passat3bg")};
  std::vector<TrafficCar> store(std::size(styles));
  std::vector<TrafficCar*> ptrs;
  for (size_t i = 0; i < std::size(styles); i++) {
    store[i].id = static_cast<int64_t>(1000 + i * 13);
    store[i].style = styles[i];
    store[i].color = 0x994422;
    store[i].x = static_cast<double>(i) * 4.0;
    store[i].z = -12.0;
    ptrs.push_back(&store[i]);
  }
  TrafficRenderer tr;
  tr.update(ptrs, {}, 1.0);
  int glbCars = 0;
  for (const ObjectPtr& carGroup : tr.group->children) {
    if (!carGroup) continue;
    Object3D* holder = carGroup->getObjectByName("exp_vehicle_rig");
    Object3D* procBody = carGroup->getObjectByName("detail by distance");
    if (!holder) continue;
    if (holder->visible) {
      glbCars++;
      int meshes = 0;
      holder->traverse([&](Object3D& o) {
        if (o.visible && o.type == ObjectType::Mesh) meshes++;
      });
      CHECK(meshes >= 10, "traffic GLB holder has real mesh geometry (%d meshes)", meshes);
      if (procBody) CHECK(!procBody->visible, "procedural traffic body hidden while GLB active");
    }
  }
  CHECK(glbCars >= static_cast<int>(std::size(styles)), "all traffic styles rendered with active GLB fleet (%d/%zu)", glbCars, std::size(styles));
  expvehicle::setEnabled(false);
}

void testBrandingDecalsInsideBody() {
  // LIVE-18: DriveSim.org decals/lettering/overlays on GLB cars must sit flush inside the car's body bounds (never floating).
  const std::string assets = assetsDir();
  if (assets.empty()) {
    std::printf("SKIP: local game_assets absent; skipping branding bounds test\n");
    return;
  }
  expvehicle::setEnabled(true);
  VehicleStream::get().setLocalDir(assets);
  const std::vector<std::string> ids = {"e39", "e39t", "e39m5", "passat3bg", "golf4", "w202", "w210", "e38"};
  for (const std::string& id : ids) {
    PlayerCar car(carModelDims(id.c_str()));
    CarVisualState vs;
    vs.wheelSteer = {0, 0, 0, 0};
    vs.wheelSpin = {0, 0, 0, 0};
    vs.wheelY = {0.32, 0.32, 0.32, 0.32};
    car.update(vs, 0.016, 1.0);
    car.root->updateMatrixWorld(true);
    ExpVehicleRig* rig = car.exterior.expRig();
    if (!rig || !rig->active()) {
      CHECK(false, "%s GLB active for branding test", id.c_str());
      continue;
    }
    Vector3 blo, bhi;
    CHECK(rig->localBounds(blo, bhi), "%s has local body bounds", id.c_str());
    // Body bounds are in holder space; check visible branding meshes in the same holder space.
    Matrix4 invHolder = rig->holder->matrixWorld.clone().invert();
    int brandingMeshes = 0;
    bool rawLetteringVisible = false;
    car.exterior.group->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      const std::string nm = plate::detail::lowerAscii(o.name);
      const std::string mn = (static_cast<Mesh&>(o).material) ? plate::detail::lowerAscii(static_cast<Mesh&>(o).material->name) : "";
      if (nm.find("lettering") != std::string::npos && o.visible) rawLetteringVisible = true;
      const bool isBrand = nm.find("decal_drivesim") != std::string::npos || mn.find("decal_drivesim") != std::string::npos ||
                           nm.find("drivesim_branding") != std::string::npos || (o.parent && o.parent->name == "exp:drivesim_branding");
      if (!isBrand) return;
      // Check ancestor visibility.
      bool vis = o.visible;
      for (const Object3D* p = o.parent; p && vis; p = p->parent) vis = vis && p->visible;
      if (!vis) return;
      Mesh& m = static_cast<Mesh&>(o);
      if (!m.geometry) return;
      const AttrPtr pos = m.geometry->position();
      if (!pos || pos->count() == 0) return;
      brandingMeshes++;
      Matrix4 rel;
      rel.multiplyMatrices(invHolder, m.matrixWorld);
      const double margin = 0.10;
      for (size_t i = 0; i < pos->count(); i++) {
        Vector3 p(pos->getX(i), pos->getY(i), pos->getZ(i));
        p.applyMatrix4(rel);
        if (p.x < blo.x - margin || p.x > bhi.x + margin || p.y < blo.y - margin || p.y > bhi.y + margin || p.z < blo.z - margin || p.z > bhi.z + margin) {
          CHECK(false, "%s: branding mesh '%s' vertex (%.3f, %.3f, %.3f) floats outside body bounds [%.3f..%.3f, %.3f..%.3f, %.3f..%.3f]",
                id.c_str(), o.name.c_str(), p.x, p.y, p.z, blo.x, bhi.x, blo.y, bhi.y, blo.z, bhi.z);
          return;
        }
      }
    });
    CHECK(!rawLetteringVisible, "%s: raw procedural lettering hidden while GLB car active", id.c_str());
    if (id == "e39m5") CHECK(brandingMeshes > 0, "e39m5 (no embedded decals) gets flush fitted DriveSim.org overlay planes");
    if (id == "e39" || id == "e39t") CHECK(brandingMeshes > 0, "%s keeps flush embedded DriveSim.org decal meshes", id.c_str());
  }
  expvehicle::setEnabled(false);
}

void testWindscreenDryNoDrops() {
  // LIVE-22: no rain, no snow, no washer => zero water drops and hidden overlay mesh,
  // even immediately after a rain-soaked frame with wet-road spray.
  expvehicle::setEnabled(false);
  PlayerCar car;
  car.setDetail(true);
  car.root->updateMatrixWorld(true);
  WindscreenView view;
  WindscreenFrame f;
  f.model = &car;
  f.detail = true;
  f.cockpit = true;
  f.dt = 0.05;
  f.rain = 0.9;
  f.snow = 0.0;
  f.temperature = 10.0;
  f.roadWet = 0.8;
  f.light = 1.0;
  for (int i = 0; i < 20; i++) view.frame(f);
  CHECK(view.screen != nullptr, "Windscreen attached for dry test");
  CHECK(view.glassMesh()->visible, "swept rain shows weather overlay");
  bool wetDrops = false;
  for (float d : view.screen->drops) wetDrops = wetDrops || d > 0.01f;
  CHECK(wetDrops, "rain builds drops on the windscreen");
  // Clear weather: rain == 0, snow == 0, no washer, even with roadWet > 0 at driving speed.
  f.rain = 0.0;
  f.snow = 0.0;
  f.roadWet = 0.8;
  for (int i = 0; i < 2; i++) {
    car.root->position.z -= 12.0 * f.dt;
    car.root->updateMatrixWorld(true);
    view.frame(f);
  }
  CHECK(!view.glassMesh()->visible, "dry weather (rain==0) hides windscreen water overlay mesh");
  bool anyWater = false;
  for (size_t i = 0; i < view.screen->drops.size(); i++) {
    anyWater = anyWater || view.screen->drops[i] > 1e-5f || view.screen->film[i] > 1e-5f || view.screen->snow[i] > 1e-5f;
  }
  CHECK(!anyWater, "dry weather leaves zero visible water drops/film/snow on glass");
  CHECK(view.obscured() <= 1e-6, "dry windscreen has zero obscuration (got %.6f)", view.obscured());
  // Fresh dry frame from scratch stays hidden and dry.
  WindscreenView fresh;
  CHECK(fresh.frame(f) >= 0.0, "fresh dry frame returns speed");
  CHECK(fresh.glassMesh() && !fresh.glassMesh()->visible, "fresh dry windscreen overlay hidden");
  bool freshWater = false;
  if (fresh.screen) {
    for (size_t i = 0; i < fresh.screen->drops.size(); i++)
      freshWater = freshWater || fresh.screen->drops[i] > 1e-5f || fresh.screen->film[i] > 1e-5f;
  }
  CHECK(!freshWater, "fresh dry windscreen starts with zero water drops");
  view.dispose();
  fresh.dispose();
}

double minVisibleMeshY(Object3D& figure, const Matrix4& invRoot) {
  double minY = 1e9;
  std::function<void(Object3D&, bool)> visit = [&](Object3D& o, bool parentVisible) {
    const bool vis = parentVisible && o.visible;
    if (!vis) return;
    if (o.type == ObjectType::Mesh) {
      Mesh& m = static_cast<Mesh&>(o);
      if (m.geometry) {
        Matrix4 rel;
        rel.multiplyMatrices(invRoot, m.matrixWorld);
        const AttrPtr pos = m.geometry->position();
        if (pos && pos->count() > 0) {
          for (size_t i = 0; i < pos->count(); i++) {
            Vector3 p(pos->getX(i), pos->getY(i), pos->getZ(i));
            p.applyMatrix4(rel);
            if (p.y < minY) minY = p.y;
          }
        } else {
          if (!m.geometry->boundingBox) m.geometry->computeBoundingBox();
          if (m.geometry->boundingBox) {
            const Box3& bb = *m.geometry->boundingBox;
            for (int c = 0; c < 8; c++) {
              Vector3 p((c & 1) ? bb.max.x : bb.min.x, (c & 2) ? bb.max.y : bb.min.y, (c & 4) ? bb.max.z : bb.min.z);
              p.applyMatrix4(rel);
              if (p.y < minY) minY = p.y;
            }
          }
        }
      }
    }
    for (const ObjectPtr& ch : o.children)
      if (ch) visit(*ch, vis);
  };
  visit(figure, true);
  return minY;
}

void testCrewFeetClamp() {
  struct ClassCase {
    const char* kind;
    Vector3 eye;
    bool isCar;
    double floorY;
  };
  const std::vector<ClassCase> classes = {
      {"car", Vector3(-0.36, 1.2, 0.2), true, 0.295},
      {"truckLight", Vector3(-0.62, 2.42, -2.55), false, 0.95},
      {"truck", Vector3(-0.62, 2.42, -2.55), false, 0.95},
      {"semi", Vector3(-0.62, 2.61, -1.83), false, 1.10},
      {"bus", Vector3(-0.72, 2.02, -4.75), false, 0.32},
      {"minibus", Vector3(-0.62, 1.75, -3.2), false, 0.36},
      {"tractor", Vector3(0.0, 2.42, 0.62), false, 1.30},
      {"tram", Vector3(0.0, 2.15, -3.35), false, 0.95},
      {"plane", Vector3(-0.3, 0.55, -0.45), false, -0.42},
      {"mobileCrane", Vector3(-0.88, 2.55, -3.25), false, 0.95},
      {"loaderCrane", Vector3(-0.62, 2.38, -3.3), false, 0.95},
      {"forklift", Vector3(0.0, 1.86, 0.2), false, 0.25},
  };
  CabinCrewState st;
  st.showDriver = true;
  st.driverPresent = true;
  st.showDualControls = true;
  st.showInstructor = true;
  st.showExaminer = true;

  const std::string assets = assetsDir();
  for (int mode = 0; mode < 2; mode++) {
    const bool use3d = mode == 1;
    if (use3d && assets.empty()) {
      std::printf("SKIP: local game_assets absent; skipping GLB crew feet check\n");
      continue;
    }
    expvehicle::setEnabled(use3d);
    if (use3d) VehicleStream::get().setLocalDir(assets);
    for (const ClassCase& c : classes) {
      const CabinLayout layout = cabinLayoutFor(c.kind, c.eye, c.isCar);
      CabinCrew crew(layout);
      crew.update(st, 0.016, 1.0);
      crew.root->updateMatrixWorld(true);
      if (use3d) CHECK(crew.using3dHumans(), "GLB humans loaded for %s", c.kind);
      const Matrix4 inv = crew.root->matrixWorld.clone().invert();
      const std::string who[3] = {"crew:driver", "crew:instructor", "crew:examiner"};
      for (int w = 0; w < 3; w++) {
        Object3D* fig = crew.root->getObjectByName(who[w]);
        if (!fig || !fig->visible) continue;
        if (w > 0 && !layout.hasDualControls) continue;
        const double minY = minVisibleMeshY(*fig, inv);
        if (minY < 1e8) {
          CHECK(minY >= c.floorY + 0.03 - 0.002, "%s %s (%s): lowest leg/shoe Y %.4f must be >= floor %.3f + 0.03",
                c.kind, who[w].c_str(), use3d ? "GLB" : "procedural", minY, c.floorY);
        }
      }
      // Passat-aligned steering layout (with real GLB steering hub) clamped too.
      if (std::string(c.kind) == "car") {
        const CabinLayout aligned = cabinLayoutWithSteering(layout, Vector3(-0.36, 0.867, -0.382), 0.185, -0.36);
        CabinCrew crew2(aligned);
        crew2.update(st, 0.016, 1.0);
        crew2.root->updateMatrixWorld(true);
        const Matrix4 inv2 = crew2.root->matrixWorld.clone().invert();
        for (int w = 0; w < 3; w++) {
          Object3D* fig = crew2.root->getObjectByName(who[w]);
          if (!fig || !fig->visible) continue;
          const double minY = minVisibleMeshY(*fig, inv2);
          if (minY < 1e8)
            CHECK(minY >= c.floorY + 0.03 - 0.002, "car-aligned %s (%s): lowest Y %.4f >= %.3f", who[w].c_str(),
                  use3d ? "GLB" : "proc", minY, c.floorY + 0.03);
        }
      }
    }
  }
  expvehicle::setEnabled(false);
}

void testDriverHandsAndGrip() {
  const std::string assets = assetsDir();
  if (assets.empty()) {
    std::printf("SKIP: local game_assets absent; skipping hand GLB checks\n");
    return;
  }
  for (const char* name : {"driver_hand_l.glb", "driver_hand_r.glb"}) {
    const std::string path = assets + "/" + name;
    const auto bytes = readBytes(path);
    CHECK(!bytes.empty(), "%s exists", name);
    if (bytes.empty()) continue;
    CHECK(bytes.size() <= static_cast<size_t>(3.45 * 1024 * 1024), "%s size %zu <= 3.45 MiB", name, bytes.size());
    CHECK(bytes.size() >= 20 && bytes[0] == 'g' && bytes[1] == 'l' && bytes[2] == 'T' && bytes[3] == 'F', "%s has glTF magic", name);
    const uint32_t jsonLen = u32le(bytes.data() + 12);
    std::string json(reinterpret_cast<const char*>(bytes.data() + 20), std::min<size_t>(jsonLen, bytes.size() - 20));
    CHECK(json.find("KHR_draco_mesh_compression") == std::string::npos, "%s has 0 Draco extension", name);
    CHECK(json.find("image/jpeg") != std::string::npos || json.find("image/png") != std::string::npos, "%s embeds baseline textures", name);
    // Every embedded JPEG must be baseline SOF0 (FF C0) and never progressive SOF2 (FF C2).
    size_t pos = 0;
    int jpegCount = 0;
    while ((pos = json.find("bufferView", pos)) != std::string::npos) {
      // (lenient check below scans image data directly)
      pos += 10;
    }
    int sof0 = 0, sof2 = 0;
    for (size_t i = 0; i + 3 < bytes.size(); i++) {
      if (bytes[i] == 0xff && bytes[i + 1] == 0xd8 && bytes[i + 2] == 0xff) {
        jpegCount++;
        // Scan markers up to SOS (FF DA) or 64 KiB for SOF0/SOF2.
        for (size_t j = i + 2; j + 1 < bytes.size() && j < i + 65536; j++) {
          if (bytes[j] == 0xff && bytes[j + 1] == 0xc0) { sof0++; break; }
          if (bytes[j] == 0xff && bytes[j + 1] == 0xc2) { sof2++; break; }
          if (bytes[j] == 0xff && bytes[j + 1] == 0xda) break;
        }
        i += 2;
      }
    }
    CHECK(jpegCount >= 1 && sof0 >= 1 && sof2 == 0, "%s: baseline SOF0 JPEGs (jpeg=%d sof0=%d sof2=%d)", name, jpegCount, sof0, sof2);
  }

  expvehicle::setEnabled(true);
  if (!assets.empty()) VehicleStream::get().setLocalDir(assets);
  CabinLayout base = cabinLayoutFor("car", Vector3(-0.36, 1.2, 0.2), true);
  const CabinLayout layout = cabinLayoutWithSteering(base, Vector3(-0.36, 0.867, -0.382), 0.185, -0.36);
  CabinCrewState st;
  st.showDriver = true;
  st.driverPresent = true;
  st.showInstructor = false;
  st.showExaminer = false;
  st.showDualControls = false;
  st.seatbelt = true;
  const double steers[] = {0.0, 0.7, -0.9};
  for (double steer : steers) {
    st.steerWheel = steer;
    CabinCrew crew(layout);
    crew.update(st, 0.016, 1.0);
    crew.update(st, 0.016, 1.0);
    crew.root->updateMatrixWorld(true);
    CHECK(crew.using3dHumans(), "driver GLB human loaded for grip test");
    Object3D* drv = crew.root->getObjectByName("crew:driver");
    CHECK(drv != nullptr, "driver figure present");
    if (!drv) continue;
    const Matrix4 invRoot = crew.root->matrixWorld.clone().invert();
    const double effSteer = std::remainder(steer, 2.0 * PI);
    const double gripAngle = std::clamp(effSteer, -1.9, 1.9);
    auto rimPoint = [&](double baseAngle) -> Vector3 {
      const double a = baseAngle - gripAngle;
      const double lx = std::cos(a) * layout.wheelRadius;
      const double ly = std::sin(a) * layout.wheelRadius;
      const double cc = std::cos(layout.wheelTilt), sn = std::sin(layout.wheelTilt);
      return Vector3(layout.wheelHub.x + lx, layout.wheelHub.y + ly * cc, layout.wheelHub.z + ly * sn);
    };
    int foundHands = 0;
    double distL = 999, distR = 999;
    std::function<void(Object3D&)> scan = [&](Object3D& o) {
      if (o.name == "anatomicalDriverHand" && o.parent) {
        const std::string pn = o.parent->name;
        const bool isLeft = pn.find("_L") != std::string::npos;
        const bool isRight = pn.find("_R") != std::string::npos;
        if (isLeft || isRight) {
          foundHands++;
          const Vector3 gripLocal(isLeft ? 0.023 : -0.023, -0.339, 0.001);
          Vector3 wp = gripLocal;
          wp.applyMatrix4(o.parent->matrixWorld);
          wp.applyMatrix4(invRoot);
          const Vector3 target = rimPoint(isLeft ? PI - 0.48 : 0.48);
          const double dist = wp.distanceTo(target);
          if (isLeft) distL = std::min(distL, dist);
          else distR = std::min(distR, dist);
        }
      }
      for (const ObjectPtr& ch : o.children)
        if (ch) scan(*ch);
    };
    scan(*drv);
    CHECK(foundHands >= 2, "both anatomical driver hands mounted (found %d)", foundHands);
    CHECK(distL <= 0.025, "left hand grip within 2.5 cm of rim at steer %.1f (dist %.4f m)", steer, distL);
    CHECK(distR <= 0.025, "right hand grip within 2.5 cm of rim at steer %.1f (dist %.4f m)", steer, distR);
  }
  expvehicle::setEnabled(false);
}

void testSettingsAndPlateEditor() {
  // Normalizer + German formatter.
  CHECK(plate::normalizePlate(" ks-fs 2026! ") == "KSFS2026", "normalize strips punctuation/spaces");
  CHECK(plate::formatGermanPlate("wobbg301") == "WOB BG 301", "compact formatted as WOB BG 301");
  CHECK(plate::formatGermanPlate(" ks-fs 2026 ") == "KS FS 2026", "explicit groups formatted");
  CHECK(plate::formatGermanPlate("wob bg 301") == "WOB BG 301", "lowercase formatted");
  CHECK(plate::formatGermanPlate("MÜ AB 9") == "MUE AB 9", "umlaut transliterated (%s)", plate::formatGermanPlate("MÜ AB 9").c_str());
  CHECK(plate::formatGermanPlate("!!!") == plate::DEFAULT_LICENSE_PLATE, "invalid input falls back to default");
  CHECK(plate::formatGermanPlate("") == plate::DEFAULT_LICENSE_PLATE, "empty falls back to default");
  CHECK(plate::sanitizeLicensePlate("ABCDEFGH12") == plate::DEFAULT_LICENSE_PLATE, "overlong plate rejected");
  CHECK(plate::formatGermanPlate("B AB 921", "X Y 1") == "B AB 921", "1-letter city accepted");

  // Settings persistence and byte-compatible defaults.
  plat::native::setLanguages({"de-DE", "de", "en"});
  static const char* const KEY = "fahrsim-baunatal.settings.v2";
  plat::localStorage().removeItem(KEY);
  const Settings d = loadSettings();
  CHECK(d.licensePlate == "WOB BG 301", "default settings plate is WOB BG 301");
  CHECK(saveSettings(d), "save defaults");
  {
    Json j;
    const auto raw = plat::localStorage().getItem(KEY);
    CHECK(raw && Json::parse(*raw, j), "defaults serialize to JSON");
    CHECK(!j.has("licensePlate"), "default licensePlate omitted to preserve byte-compatible 1.7.7 JSON");
  }
  Settings custom = d;
  custom.licensePlate = "KS FS 2026";
  CHECK(saveSettings(custom), "save custom plate");
  {
    const Settings back = loadSettings();
    CHECK(back.licensePlate == "KS FS 2026", "custom licensePlate persists (%s)", back.licensePlate.c_str());
    CHECK(plate::currentText() == "KS FS 2026", "loadSettings syncs live plate editor (%s)", plate::currentText().c_str());
  }
  // Invalid or wrong-type stored values sanitize to default.
  plat::localStorage().setItem(KEY, R"({"version":3,"licensePlate":"!!!"})");
  CHECK(loadSettings().licensePlate == "WOB BG 301", "invalid stored plate sanitizes to default");
  plat::localStorage().setItem(KEY, R"({"version":3,"licensePlate":42})");
  CHECK(loadSettings().licensePlate == "WOB BG 301", "wrong-type stored plate keeps default");
  // Normalized stored value is accepted.
  plat::localStorage().setItem(KEY, R"({"version":3,"licensePlate":"wobbg301"})");
  CHECK(loadSettings().licensePlate == "WOB BG 301", "stored compact plate normalized");
  {
    Settings reset = custom;
    CHECK(resetSettings(reset).licensePlate == "WOB BG 301", "resetSettings restores default plate");
  }

  // Live plate regeneration on plain car and GLB Passat + 3D hit-test.
  plate::setLicensePlate("WOB BG 301");
  {
    CarExteriorOptions opts;
    opts.plate = "KS FS 2026";
    CarExterior plain(0x3060c0, opts);
    plain.group->updateMatrixWorld(true);
    Object3D* pf = nullptr;
    Object3D* pr = nullptr;
    plain.group->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      if (o.userData.count("plate")) {
        if (o.userData["plate"] < 0) pf = &o;
        else pr = &o;
      }
    });
    CHECK(pf && pr, "plain car has tagged front/rear plate meshes");
    if (pf && pr) {
      auto& mf = static_cast<Mesh&>(*pf);
      auto& mr = static_cast<Mesh&>(*pr);
      CHECK(mf.material != mr.material, "plain front/rear use separate materials");
      CHECK(mf.material && mr.material && mf.material->map && mr.material->map, "plain plates have live maps");
      CHECK(mf.material->map != mr.material->map, "front and rear textures differ (rear has seals)");
      const TexturePtr oldFront = mf.material->map;
      const TexturePtr oldRear = mr.material->map;
      plate::applyLicensePlateToRoot(*plain.group, "B HS 123", true);
      CHECK(mf.material->map != oldFront && mr.material->map != oldRear, "live plate edit regenerates front & rear textures");
      CHECK(plate::currentText() == "B HS 123", "global plate text updated");
      // 3D hit-test against plain rear plate.
      auto cam = perspectiveCamera(55, 16.0 / 9.0, 0.05, 100.0);
      const Vector3 rp(0, 0.66, plain.shell.zRear + 0.012);
      cam->position.set(0, 0.66, plain.shell.zRear + 2.0);
      cam->lookAt(rp);
      cam->updateMatrixWorld(true);
      const Vector3 ndc3 = rp.clone().project(*cam);
      const plate::PlateHit hit = plate::pickPlateNdc(*plain.group, *cam, Vector2(ndc3.x, ndc3.y));
      CHECK(hit.hit && hit.rear, "3D raycast hits plain rear license plate (hit=%d rear=%d)", hit.hit, hit.rear);
      const plate::PlateHit miss = plate::pickPlateNdc(*plain.group, *cam, Vector2(0.95, 0.95));
      CHECK(!miss.hit, "3D raycast misses plate outside its bounds");
    }
  }
  // GLB Passat live edit + hit-test.
  const std::string assets = assetsDir();
  if (assets.empty()) {
    std::printf("SKIP: local game_assets absent; skipping GLB Passat live edit test\n");
  } else {
  expvehicle::setEnabled(true);
  VehicleStream::get().setLocalDir(assets);
  {
    PlayerCar car(carModelDims("passat3bg"));
    CarVisualState vs;
    vs.wheelSteer = {0, 0, 0, 0};
    vs.wheelSpin = {0, 0, 0, 0};
    vs.wheelY = {0.32, 0.32, 0.32, 0.32};
    car.update(vs, 0.016, 1.0);
    car.root->updateMatrixWorld(true);
    if (car.exterior.expRig()) {
      std::vector<Mesh*> plateMs;
      car.exterior.expRig()->holder->traverse([&](Object3D& o) {
        if (o.type != ObjectType::Mesh || !o.visible) return;
        auto& m = static_cast<Mesh&>(o);
        if (m.material && plate::detail::isPlateMaterialNameLower(plate::detail::lowerAscii(m.material->name))) plateMs.push_back(&m);
      });
      CHECK(plateMs.size() >= 2, "Passat GLB plate meshes found for live edit (%zu)", plateMs.size());
      if (plateMs.size() >= 2) {
        const TexturePtr before0 = plateMs[0]->material->map;
        plate::applyLicensePlateToRoot(*car.exterior.expRig()->holder, "KS FS 2026", true);
        bool changed = false;
        for (Mesh* m : plateMs) changed = changed || (m->material->map != before0);
        CHECK(changed, "Passat GLB plate textures regenerate on live edit");
        car.root->updateMatrixWorld(true);
        Vector3 rearPos;
        bool gotRear = false;
        car.exterior.expRig()->holder->traverse([&](Object3D& o) {
          if (gotRear) return;
          if (o.name == "Merged_Rear_License_Plate_Pivot" || o.name == "Rear_License_Plate_Pivot") {
            o.getWorldPosition(rearPos);
            gotRear = true;
          }
        });
        if (!gotRear) {
          car.exterior.expRig()->holder->traverse([&](Object3D& o) {
            if (o.type != ObjectType::Mesh || gotRear) return;
            Mesh& m = static_cast<Mesh&>(o);
            if (!m.material || !m.geometry || !plate::detail::isPlateMaterialNameLower(plate::detail::lowerAscii(m.material->name))) return;
            std::string ctx = plate::detail::lowerAscii(o.name);
            if (o.parent) ctx += " " + plate::detail::lowerAscii(o.parent->name);
            if (ctx.find("rear") == std::string::npos) return;
            if (!m.geometry->boundingBox) m.geometry->computeBoundingBox();
            if (!m.geometry->boundingBox) return;
            const Box3& bb = *m.geometry->boundingBox;
            Vector3 c((bb.min.x + bb.max.x) * 0.5, (bb.min.y + bb.max.y) * 0.5, (bb.min.z + bb.max.z) * 0.5);
            c.applyMatrix4(m.matrixWorld);
            rearPos.copy(c);
            gotRear = true;
          });
        }
        CHECK(gotRear, "Passat rear plate mesh found for hit-test");
        auto cam = perspectiveCamera(55, 16.0 / 9.0, 0.05, 100.0);
        cam->position.set(rearPos.x, rearPos.y, rearPos.z + 1.5);
        cam->lookAt(rearPos);
        cam->updateMatrixWorld(true);
        const Vector3 ndc3 = rearPos.clone().project(*cam);
        const plate::PlateHit hit = plate::pickPlateNdc(*car.root, *cam, Vector2(ndc3.x, ndc3.y));
        CHECK(hit.hit && hit.rear, "3D raycast hits Passat GLB rear license plate (hit=%d rear=%d)", hit.hit, hit.rear);
      }
    } else {
      CHECK(false, "Passat ExpVehicleRig created");
    }
  }
  expvehicle::setEnabled(false);
  }
  plate::setLicensePlate("WOB BG 301");
  plat::localStorage().removeItem(KEY);
}

void testFleetDriverSeatingInsideCabin() {
  // 3.1.5: Driver seat and first-person eye must anchor behind the real GLB steering wheel inside the cabin
  // across ALL vehicle classes (especially D1 minibus, city bus, tractor, trucks, semi, cranes, forklift) — never on the hood!
  {
    const CabinLayout miniBase = cabinLayoutFor("minibus", Vector3(-0.62, 1.75, -2.20), false);
    const CabinLayout miniAligned = cabinLayoutWithSteering(miniBase, Vector3(-0.415, 1.044, -0.545), 0.196, -0.525);
    CHECK(std::fabs(miniAligned.driverSeat.x - (-0.415)) < 1e-4, "minibus driver X matches GLB steering wheel");
    CHECK(miniAligned.driverSeat.z > -0.25 && miniAligned.driverSeat.z < 0.05,
          "minibus driver Z sits in cabin behind steering wheel, never on hood (z=%.3f)", miniAligned.driverSeat.z);
    CHECK(miniAligned.driverSeat.y > 0.65 && miniAligned.driverSeat.y < 0.78,
          "minibus driver Y sits on seat cushion (y=%.3f)", miniAligned.driverSeat.y);

    const CabinLayout busBase = cabinLayoutFor("bus", Vector3(-0.62, 2.02, -4.75), false);
    const CabinLayout busAligned = cabinLayoutWithSteering(busBase, Vector3(-0.740, 1.030, -5.040), 0.229, -0.975);
    CHECK(std::fabs(busAligned.driverSeat.x - (-0.740)) < 1e-4, "city bus driver X matches GLB steering wheel");
    CHECK(busAligned.driverSeat.y > 0.80 && busAligned.driverSeat.y < 0.92,
          "city bus flat-wheel driver Y sits on air-suspension cushion (y=%.3f)", busAligned.driverSeat.y);
    CHECK(busAligned.driverSeat.z > -4.70 && busAligned.driverSeat.z < -4.50,
          "city bus driver Z sits behind flat steering wheel (z=%.3f)", busAligned.driverSeat.z);
  }

  const std::string assets = assetsDir();
  if (assets.empty()) {
    std::printf("SKIP: local game_assets absent; skipping GLB fleet driver seating check\n");
    return;
  }
  expvehicle::setEnabled(true);
  VehicleStream::get().setLocalDir(assets);

  CarVisualState vs;
  vs.wheelSteer = {0, 0, 0, 0};
  vs.wheelSpin = {0, 0, 0, 0};
  vs.wheelY = {0.5, 0.5, 0.5, 0.5};

  CabinCrewState st;
  st.showDriver = true;
  st.driverPresent = true;
  st.hideDriverHead = false;
  st.seatbelt = true;

  auto checkModel = [&](const char* label, const char* kind, VehicleModel& model, const Vector3& procEye) {
    model.updateCrew(kind, st, 0.016, 1.0, false);
    const ExpVehicleRig* rig = model.experimentalRig();
    CHECK(rig != nullptr && rig->active(), "%s exposes active experimentalRig()", label);
    const CabinCrew* crew = model.cabinCrew();
    CHECK(crew != nullptr && crew->root && crew->root->visible, "%s builds visible CabinCrew", label);
    if (!rig || !rig->active() || !crew) return;
    Vector3 swC;
    double swR = 0.0;
    CHECK(rig->steeringWheelLocal(swC, swR), "%s GLB exposes steeringWheelLocal", label);
    const Vector3 seat = crew->layout().driverSeat;
    CHECK(std::fabs(seat.x - swC.x) < 0.05, "%s driver X (%.3f) aligns with GLB wheel X (%.3f)", label, seat.x, swC.x);
    CHECK(seat.z > swC.z + 0.30 && seat.z < swC.z + 0.60,
          "%s driver Z (%.3f) sits behind GLB steering wheel Z (%.3f)", label, seat.z, swC.z);
    CHECK(std::fabs(model.eye.x - swC.x) < 0.08, "%s eye X (%.3f) aligns with GLB wheel X (%.3f)", label, model.eye.x, swC.x);
    CHECK(model.eye.z > swC.z + 0.25 && model.eye.z < swC.z + 0.65,
          "%s eye Z (%.3f) sits inside cab behind GLB wheel Z (%.3f)", label, model.eye.z, swC.z);
    Vector3 blo, bhi;
    if (rig->localBounds(blo, bhi)) {
      CHECK(seat.z > blo.z + 0.70 && seat.z < bhi.z - 0.30,
            "%s driver Z (%.3f) stays inside body bounds [%.2f, %.2f] (never on hood)", label, seat.z, blo.z, bhi.z);
      CHECK(seat.y > blo.y + 0.25 && seat.y < bhi.y - 0.50,
            "%s driver Y (%.3f) stays inside cabin height [%.2f, %.2f]", label, seat.y, blo.y, bhi.y);
    }
    (void)procEye;
  };

  {
    PlayerBus mini(MINIBUS);
    const Vector3 baseEye = mini.eye;
    mini.update(vs, 0.016, 1.0);
    checkModel("D1 minibus (minibus_sprinter)", "minibus", mini, baseEye);
    expvehicle::setEnabled(false);
    mini.update(vs, 0.016, 1.0);
    CHECK(mini.eye.distanceTo(baseEye) < 1e-5, "D1 minibus restores procedural eye when GLB disabled");
    expvehicle::setEnabled(true);
  }
  {
    PlayerBus bus(BUS);
    const Vector3 baseEye = bus.eye;
    bus.update(vs, 0.016, 1.0);
    checkModel("City bus (bus_citaro)", "bus", bus, baseEye);
    CHECK(bus.experimentalRig()->steeringWheelTilt() < -0.75,
          "bus_citaro recovers flat steering wheel tilt (%.3f rad)", bus.experimentalRig()->steeringWheelTilt());
  }
  {
    PlayerTractor tractor;
    const Vector3 baseEye = tractor.eye;
    tractor.update(vs, 0.016, 1.0);
    checkModel("Tractor (tractor_fendt)", "tractor", tractor, baseEye);
  }
  {
    PlayerTruck truck7(LIGHT_TRUCK);
    const Vector3 baseEye = truck7.eye;
    truck7.update(vs, 0.016, 1.0);
    checkModel("Light truck 7.5t (box_truck_7t5)", "truckLight", truck7, baseEye);
  }
  {
    PlayerTruck truck12(TRUCK);
    const Vector3 baseEye = truck12.eye;
    truck12.update(vs, 0.016, 1.0);
    checkModel("Truck 12t (box_truck_12t)", "truck", truck12, baseEye);
  }
  {
    PlayerRigid rigid;
    const Vector3 baseEye = rigid.eye;
    rigid.update(vs, 0.016, 1.0);
    checkModel("Heavy rigid 26t (box_truck_26t)", "truckHeavy", rigid, baseEye);
  }
  {
    PlayerSemi semi;
    const Vector3 baseEye = semi.eye;
    semi.update(vs, 0.016, 1.0);
    checkModel("Semi tractor (semi_tractor)", "semi", semi, baseEye);
  }
  {
    MobileCraneModel mc("full");
    const Vector3 baseEye = mc.eye;
    mc.update(vs, 0.016, 1.0);
    checkModel("Mobile crane (mobile_crane)", "mobileCrane", mc, baseEye);
    CHECK(mc.crewParent() != mc.root.get(), "MobileCraneModel attaches CabinCrew to carrier body group");
  }
  {
    LoaderCraneModel lc("full");
    const Vector3 baseEye = lc.eye;
    lc.update(vs, 0.016, 1.0);
    checkModel("Loader crane (loader_crane_truck)", "loaderCrane", lc, baseEye);
    CHECK(lc.crewParent() != lc.root.get(), "LoaderCraneModel attaches CabinCrew to carrier body group");
  }
  {
    ForkliftModel fk("full");
    const Vector3 baseEye = fk.eye;
    Forklift fsim;
    fsim.place(0, 0, 0, 0);
    fk.pose(fsim, 1.0);
    checkModel("Forklift (forklift_25)", "forklift", fk, baseEye);
    CHECK(fk.crewParent() != fk.root.get(), "ForkliftModel attaches CabinCrew to tipping body group");
    fk.setOperator(true);
    fk.pose(fsim, 1.016);
    CHECK(fk.cabinCrew() && fk.cabinCrew()->root->visible, "Forklift CabinCrew remains visible after pose()");
  }

  expvehicle::setEnabled(false);
}

}  // namespace

int main() {
  testPlateBrightness();
  testWindscreenFlow();
  testWindscreenDryNoDrops();
  testCockpitDualControlsNoSecondWheel();
  testCrewFeetClamp();
  testDriverHandsAndGrip();
  testFleetDriverSeatingInsideCabin();
  testTrafficAllStylesUseGLB();
  testBrandingDecalsInsideBody();
  testSettingsAndPlateEditor();
  if (fails) {
    std::printf("%d FAILED\n", fails);
    return 1;
  }
  std::printf("vehicle_visuals_plate_crew_test: ok\n");
  return 0;
}
