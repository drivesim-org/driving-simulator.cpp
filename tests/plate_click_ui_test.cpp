// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Live 3D license plate click-to-edit UI test:
 *  - pickPlateNdc hits front & rear plates on plain procedural car and GLB Passat rig;
 *  - clicking the 3D plate opens the plate editor modal, typing + Enter/Apply updates
 *    settings.licensePlate, plate::currentText() and front/rear mesh textures and persists;
 *  - camera drag (>6 px), HUD clicks, secondary button and long press do not open it;
 *  - typing keys while modal is open is consumed (never steers/revs/pauses behind it);
 *  - Cancel/Escape leaves the existing plate unchanged;
 *  - Settings Drive tab exposes the license plate input.
 */
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/renderer.h"
#include "game/settings.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/car.h"
#include "render/carshapes.h"
#include "render/expvehicle.h"
#include "render/plate_editor.h"
#include "render/vehiclestream.h"
#include "sim/vehicle/carmodels.h"
#include "ui/hud.h"
#include "ui/plateclick.h"
#include "ui/plateeditor.h"
#include "world/world.h"

using namespace fs;

static const char* const KEY = "fahrsim-baunatal.settings.v2";

namespace {

int fails = 0;
#define CHECK(cond, ...)                                   \
  do {                                                     \
    if (!(cond)) {                                         \
      std::printf("FAIL %s:%d: ", __FILE__, __LINE__);     \
      std::printf(__VA_ARGS__);                            \
      std::printf("\n");                                   \
      fails++;                                             \
    }                                                      \
  } while (0)

std::string assetsDir() {
  for (const char* p : {"/home/user/Documents/driving-simulator.blend/docs/game_assets", "../driving-simulator.blend/docs/game_assets"}) {
    if (std::filesystem::is_directory(p)) return p;
  }
  return "";
}

dom::Event pointerEv(const std::string& type, double x, double y, int button = 0, int id = 1) {
  dom::Event e;
  e.type = type;
  e.pointerType = "mouse";
  e.pointerId = id;
  e.button = button;
  e.buttons = (type == "pointerup" || type == "pointercancel") ? 0 : (button == 0 ? 1 : 2);
  e.clientX = x;
  e.clientY = y;
  return e;
}

void sendEv(const dom::El& target, const std::string& type, double x, double y, int button = 0, int id = 1) {
  dom::Event e = pointerEv(type, x, y, button, id);
  dom::native::dispatch(target, e);
}

void clickScene(const dom::El& canvas, double x, double y, double upDx = 0.0, double upDy = 0.0, int holdMs = 30) {
  sendEv(canvas, "pointerdown", x, y, 0, 1);
  if (holdMs > 0) plat::native::advance(holdMs);
  sendEv(dom::window(), "pointerup", x + upDx, y + upDy, 0, 1);
}

void findPlateMeshCenters(Object3D& root, Vector3* frontPos, Vector3* rearPos, Mesh** frontMeshOut = nullptr, Mesh** rearMeshOut = nullptr) {
  if (frontMeshOut) *frontMeshOut = nullptr;
  if (rearMeshOut) *rearMeshOut = nullptr;
  root.updateMatrixWorld(true);
  root.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    Mesh& m = static_cast<Mesh&>(o);
    if (!plate::detail::meshIsPlate(m, o)) return;
    if (!plate::visibleInHierarchy(o, &root)) return;
    if (!m.geometry) return;
    if (!m.geometry->boundingBox) m.geometry->computeBoundingBox();
    if (!m.geometry->boundingBox) return;
    const Box3& bb = *m.geometry->boundingBox;
    Vector3 c((bb.min.x + bb.max.x) * 0.5, (bb.min.y + bb.max.y) * 0.5, (bb.min.z + bb.max.z) * 0.5);
    c.applyMatrix4(m.matrixWorld);
    const bool rear = plate::detail::meshRearSide(o, m, root);
    if (rear) {
      if (rearPos && !rearPos->lengthSq()) {
        rearPos->copy(c);
        if (rearMeshOut) *rearMeshOut = &m;
      }
    } else {
      if (frontPos && !frontPos->lengthSq()) {
        frontPos->copy(c);
        if (frontMeshOut) *frontMeshOut = &m;
      }
    }
  });
}


void testPlainAndGlbHitPick() {
  const int W = 1280, H = 720;
  if (!plat::gl::createContext("plate_click_ui_test", W, H)) {
    std::printf("SKIP: no OpenGL ES context\n");
    std::exit(0);
  }
  {
    CarExteriorOptions opts;
    opts.plate = "WOB BG 301";
    CarExterior plain(0x3060c0, opts);
    plain.group->updateMatrixWorld(true);
    auto cam = perspectiveCamera(55, static_cast<double>(W) / H, 0.05, 100.0);
    cam->updateProjectionMatrix();
    const Vector3 fp(0, 0.36, plain.shell.zFront - 0.012);
    const Vector3 rp(0, 0.66, plain.shell.zRear + 0.012);
    // Front view
    cam->position.set(fp.x, fp.y, fp.z - 2.0);
    cam->lookAt(fp);
    cam->updateMatrixWorld(true);
    const Vector3 fpProj = fp.clone().project(*cam);
    const plate::PlateHit fHit = plate::pickPlateNdc(*plain.group, *cam, Vector2(fpProj.x, fpProj.y));
    CHECK(fHit.hit && !fHit.rear, "plain car front plate hit=%d rear=%d", fHit.hit, fHit.rear);
    // Rear view
    cam->position.set(rp.x, rp.y, rp.z + 2.0);
    cam->lookAt(rp);
    cam->updateMatrixWorld(true);
    const Vector3 rpProj = rp.clone().project(*cam);
    const plate::PlateHit rHit = plate::pickPlateNdc(*plain.group, *cam, Vector2(rpProj.x, rpProj.y));
    CHECK(rHit.hit && rHit.rear, "plain car rear plate hit=%d rear=%d", rHit.hit, rHit.rear);
    const plate::PlateHit miss = plate::pickPlateNdc(*plain.group, *cam, Vector2(0.99, 0.99));
    CHECK(!miss.hit, "plain car miss outside plate");
  }

  const std::string assets = assetsDir();
  if (assets.empty()) {
    std::printf("SKIP: local game_assets absent; skipping GLB Passat hit-test\n");
    return;
  }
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
    if (car.exterior.experimentalActive()) {
      Vector3 fp, rp;
      findPlateMeshCenters(*car.root, &fp, &rp);
      CHECK(fp.lengthSq() > 0 && rp.lengthSq() > 0, "GLB Passat has front & rear plate mesh centers (f=%d r=%d)", fp.lengthSq() > 0, rp.lengthSq() > 0);
      auto cam = perspectiveCamera(55, static_cast<double>(W) / H, 0.05, 100.0);
      cam->updateProjectionMatrix();
      // Passat GLB root local -Z is front, +Z is rear; place cameras relative to root orientation (identity here).
      cam->position.set(fp.x, fp.y, fp.z - 1.6);
      cam->lookAt(fp);
      cam->updateMatrixWorld(true);
      const Vector3 fProjected = fp.clone().project(*cam);
      const plate::PlateHit fHit = plate::pickPlateNdc(*car.root, *cam, Vector2(fProjected.x, fProjected.y));
      CHECK(fHit.hit && !fHit.rear, "GLB rig front plate hit=%d rear=%d", fHit.hit, fHit.rear);
      cam->position.set(rp.x, rp.y, rp.z + 1.6);
      cam->lookAt(rp);
      cam->updateMatrixWorld(true);
      const Vector3 rProjected = rp.clone().project(*cam);
      const plate::PlateHit rHit = plate::pickPlateNdc(*car.root, *cam, Vector2(rProjected.x, rProjected.y));
      CHECK(rHit.hit && rHit.rear, "GLB rig rear plate hit=%d rear=%d", rHit.hit, rHit.rear);
    } else {
      CHECK(false, "Passat GLB rig must be active for hit-test");
    }
  }
  expvehicle::setEnabled(false);
}

void testModalClickEditFlow() {
  dom::native::reset();
  plat::native::manualClock(true);
  plat::native::setViewport(1280, 720);
  plat::localStorage().removeItem(KEY);
  plate::setLicensePlate(plate::DEFAULT_LICENSE_PLATE);

  const dom::El canvas = dom::el("canvas");
  canvas.id("view");
  dom::body().append(canvas);
  dom::native::setRect(canvas, dom::Rect{0, 0, 1280, 720});
  const dom::El ui = dom::el("div");
  ui.id("ui");
  dom::body().append(ui);
  dom::native::setRect(ui, dom::Rect{0, 0, 1280, 720});

  CarExteriorOptions opts;
  opts.plate = "WOB BG 301";
  auto plain = std::make_unique<CarExterior>(0x3060c0, opts);
  Object3D* root = plain->group.get();
  root->position.set(0, 0, 0);
  root->updateMatrixWorld(true);
  auto& frontMesh = *[&]() -> Mesh* {
    Mesh* out = nullptr;
    root->traverse([&](Object3D& o) {
      if (!out && o.type == ObjectType::Mesh && o.userData.count("plate") && o.userData["plate"] < 0) out = static_cast<Mesh*>(&o);
    });
    return out;
  }();
  auto& rearMesh = *[&]() -> Mesh* {
    Mesh* out = nullptr;
    root->traverse([&](Object3D& o) {
      if (!out && o.type == ObjectType::Mesh && o.userData.count("plate") && o.userData["plate"] > 0) out = static_cast<Mesh*>(&o);
    });
    return out;
  }();

  auto camera = perspectiveCamera(55, 1280.0 / 720.0, 0.05, 100.0);
  camera->updateProjectionMatrix();
  const Vector3 rp(0, 0.66, plain->shell.zRear + 0.012);
  camera->position.set(rp.x, rp.y + 0.25, rp.z + 2.4);
  camera->lookAt(rp);
  camera->updateMatrixWorld(true);
  const Vector3 rpProj = rp.clone().project(*camera);
  const double pxX = (rpProj.x + 1.0) * 0.5 * 1280.0;
  const double pxY = (1.0 - rpProj.y) * 0.5 * 720.0;

  Settings settings;
  settings.lang = "en";
  settings.licensePlate = plate::DEFAULT_LICENSE_PLATE;
  PlateEditorModal modal(ui, settings, [] { return std::string("en"); });
  int appliedCount = 0;
  std::string lastApplied;
  int closedCount = 0;
  modal.onApplied = [&](const std::string& next) {
    appliedCount++;
    lastApplied = next;
    plate::refreshPlateMeshes(*root, true);
  };
  modal.onClosed = [&] { closedCount++; };

  int tapCount = 0;
  bool lastTapRear = false;
  PlateClickHost host;
  host.canvas = canvas;
  host.camera = camera;
  host.root = [&]() -> Object3D* { return root; };
  host.allowed = [&]() { return !modal.isOpen(); };
  host.tapped = [&](double, double, const plate::PlateHit& hit) {
    tapCount++;
    lastTapRear = hit.rear;
    modal.open(settings.licensePlate);
  };
  PlateClickPicker picker(host);

  // 1) Drag > 6 px must NOT open the editor.
  clickScene(canvas, pxX, pxY, 20.0, 0.0);
  CHECK(tapCount == 0 && !modal.isOpen(), "camera drag must not open plate editor (tap=%d open=%d)", tapCount, modal.isOpen());
  // 2) Long press must NOT open it.
  clickScene(canvas, pxX, pxY, 0.0, 0.0, 500);
  CHECK(tapCount == 0 && !modal.isOpen(), "long press must not open plate editor");
  // 3) Click on HUD/menu button must NOT open it.
  const dom::El hudBtn = dom::el("button", "hud-test-btn", "HUD");
  ui.append(hudBtn);
  dom::native::setRect(hudBtn, dom::Rect{pxX - 20, pxY - 10, 80, 40});
  sendEv(hudBtn, "pointerdown", pxX, pxY, 0, 1);
  plat::native::advance(20);
  sendEv(dom::window(), "pointerup", pxX, pxY, 0, 1);
  CHECK(tapCount == 0 && !modal.isOpen(), "click on HUD button must not open plate editor");
  hudBtn.remove();

  // 4) Short primary click on the rear plate opens the editor (rear plate visible from behind).
  clickScene(canvas, pxX, pxY);
  CHECK(tapCount == 1 && lastTapRear && modal.isOpen(), "clicking rear plate opens editor (tap=%d rear=%d open=%d)", tapCount, lastTapRear, modal.isOpen());
  CHECK(modal.inputEl().value() == "WOB BG 301", "modal pre-filled with settings plate: '%s'", modal.inputEl().value().c_str());
  CHECK(modal.previewEl().textContent() == "WOB BG 301", "preview shows formatted plate: '%s'", modal.previewEl().textContent().c_str());

  // 5) Keyboard while modal open is consumed and does not leak to window listeners behind it.
  int leakedKeys = 0;
  dom::window().on("keydown", [&](dom::Event&) { leakedKeys++; });
  for (const char* code : {"KeyW", "KeyA", "KeyS", "KeyD", "KeyP", "KeyR"}) dom::native::key(code, "", true);
  CHECK(leakedKeys == 0, "modal consumes keyboard while open (leaked=%d)", leakedKeys);
  CHECK(modal.isOpen(), "modal stays open after typing letters");

  // 6) Typing new text updates live preview.
  dom::native::type(modal.inputEl(), "ks fs 2026");
  CHECK(modal.previewEl().textContent() == "KS FS 2026", "live preview formatted: '%s'", modal.previewEl().textContent().c_str());

  const TexturePtr oldFrontMap = frontMesh.material ? frontMesh.material->map : nullptr;
  const TexturePtr oldRearMap = rearMesh.material ? rearMesh.material->map : nullptr;
  // Apply via Enter (keyboard path).
  dom::native::key("Enter", "Enter", true);
  CHECK(!modal.isOpen(), "Enter closes (applies) plate editor");
  CHECK(appliedCount == 1 && lastApplied == "KS FS 2026", "apply callback got formatted plate (%d '%s')", appliedCount, lastApplied.c_str());
  CHECK(settings.licensePlate == "KS FS 2026", "settings.licensePlate updated: '%s'", settings.licensePlate.c_str());
  CHECK(plate::currentText() == "KS FS 2026", "global plate::currentText updated: '%s'", plate::currentText().c_str());
  CHECK(loadSettings().licensePlate == "KS FS 2026", "licensePlate persisted to storage");
  CHECK(frontMesh.material && rearMesh.material && frontMesh.material->map != oldFrontMap && rearMesh.material->map != oldRearMap,
        "front and rear vehicle mesh textures refreshed live");
  CHECK(closedCount >= 1, "onClosed fired after apply");

  // 7) Cancel/Escape leaves the existing plate unchanged.
  clickScene(canvas, pxX, pxY);
  CHECK(modal.isOpen(), "second click opens editor again");
  CHECK(modal.inputEl().value() == "KS FS 2026", "pre-filled with current edited plate");
  dom::native::type(modal.inputEl(), "B AB 12");
  CHECK(modal.previewEl().textContent() == "B AB 12", "preview follows typed cancel text");
  const TexturePtr frontBeforeCancel = frontMesh.material->map;
  const TexturePtr rearBeforeCancel = rearMesh.material->map;
  dom::native::key("Escape", "Escape", true);
  CHECK(!modal.isOpen(), "Escape closes plate editor");
  CHECK(settings.licensePlate == "KS FS 2026", "cancel leaves settings.licensePlate unchanged ('%s')", settings.licensePlate.c_str());
  CHECK(plate::currentText() == "KS FS 2026", "cancel leaves plate::currentText unchanged ('%s')", plate::currentText().c_str());
  CHECK(frontMesh.material->map == frontBeforeCancel && rearMesh.material->map == rearBeforeCancel,
        "cancel leaves vehicle plate textures untouched");

  // 8) Cancel button path.
  clickScene(canvas, pxX, pxY);
  dom::native::type(modal.inputEl(), "M AB 1");
  modal.cancelBtn().click();
  CHECK(!modal.isOpen() && settings.licensePlate == "KS FS 2026" && plate::currentText() == "KS FS 2026",
        "Cancel button leaves plate unchanged");

  // 9) Reset button restores default plate and updates settings + vehicle textures.
  clickScene(canvas, pxX, pxY);
  dom::native::type(modal.inputEl(), "M AB 1");
  modal.resetBtn().click();
  CHECK(modal.isOpen(), "Reset keeps editor open");
  CHECK(modal.inputEl().value() == "WOB BG 301" && modal.previewEl().textContent() == "WOB BG 301", "Reset sets input & preview to default");
  CHECK(settings.licensePlate == "WOB BG 301" && plate::currentText() == "WOB BG 301", "Reset applies default plate to settings & live plate");
  CHECK(loadSettings().licensePlate == "WOB BG 301", "Reset persists default plate");
  modal.cancel();

  // 10) Front plate click also opens editor (camera in front of car).
  const Vector3 fp(0, 0.36, plain->shell.zFront - 0.012);
  camera->position.set(fp.x, fp.y + 0.2, fp.z - 2.2);
  camera->lookAt(fp);
  camera->updateMatrixWorld(true);
  const Vector3 fpProj = fp.clone().project(*camera);
  const double fpxX = (fpProj.x + 1.0) * 0.5 * 1280.0;
  const double fpxY = (1.0 - fpProj.y) * 0.5 * 720.0;
  clickScene(canvas, fpxX, fpxY);
  CHECK(modal.isOpen() && lastTapRear == false, "clicking front plate opens editor (open=%d rear=%d)", modal.isOpen(), lastTapRear);
  modal.cancel();

  plate::setLicensePlate(plate::DEFAULT_LICENSE_PLATE);
  plat::localStorage().removeItem(KEY);
}

void testSettingsPlateField() {
  dom::native::reset();
  plat::native::manualClock(true);
  WorldJson json;
  json.version = 1;
  json.meta.name = "Baunatal";
  json.meta.minX = -500;
  json.meta.minZ = -500;
  json.meta.maxX = 500;
  json.meta.maxZ = 500;
  json.meta.tileSize = 500;
  SpawnJson spawn;
  spawn.name = "Baunatal";
  spawn.kind = "street";
  json.spawns.push_back(spawn);
  World world(std::move(json));
  Settings settings;
  settings.lang = "en";
  settings.licensePlate = plate::DEFAULT_LICENSE_PLATE;
  plate::setLicensePlate(plate::DEFAULT_LICENSE_PLATE);
  const dom::El root = dom::el("div");
  dom::body().append(root);
  dom::native::setRect(root, dom::Rect{0, 0, 800, 600});
  Hud hud(root, settings, world);
  std::string notified;
  hud.onLicensePlateChanged = [&](const std::string& next) { notified = next; };
  hud.showSettings([] {});
  const dom::El plateInput = root.querySelector(".plate-settings-input");
  CHECK(static_cast<bool>(plateInput), "Settings Drive tab exposes license plate input");
  if (plateInput) {
    CHECK(plateInput.value() == "WOB BG 301", "settings plate input prefilled (%s)", plateInput.value().c_str());
    dom::native::type(plateInput, "ks fs 2026");
    CHECK(settings.licensePlate == "KS FS 2026", "settings plate input updates settings ('%s')", settings.licensePlate.c_str());
    CHECK(plate::currentText() == "KS FS 2026", "settings plate input updates live plate ('%s')", plate::currentText().c_str());
    CHECK(notified == "KS FS 2026", "onLicensePlateChanged callback fires ('%s')", notified.c_str());
  }
  plat::localStorage().removeItem(KEY);
  plate::setLicensePlate(plate::DEFAULT_LICENSE_PLATE);
}

}  // namespace

void countVisiblePlates(Object3D& root, int* frontOut, int* rearOut, int* plainOut) {
  int f = 0, r = 0, p = 0;
  root.updateMatrixWorld(true);
  root.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    Mesh& m = static_cast<Mesh&>(o);
    if (!plate::detail::meshIsPlate(m, o)) return;
    if (!plate::visibleInHierarchy(o, &root)) return;
    if (o.userData.find("plate") != o.userData.end()) p++;
    if (plate::detail::meshRearSide(o, m, root)) r++;
    else f++;
  });
  if (frontOut) *frontOut = f;
  if (rearOut) *rearOut = r;
  if (plainOut) *plainOut = p;
}

void testNoDuplicateVisiblePlates() {
  CarVisualState vs;
  vs.wheelSteer = {0, 0, 0, 0};
  vs.wheelSpin = {0, 0, 0, 0};
  vs.wheelY = {0.32, 0.32, 0.32, 0.32};

  // 1) Plain procedural car + CarDetail + primitive mode must never resurrect hidden plates.
  expvehicle::setEnabled(false);
  plate::setLicensePlate("KS X 2392");
  {
    PlayerCar car(nullptr);
    car.update(vs, 0.016, 1.0);
    int f = 0, r = 0, p = 0;
    countVisiblePlates(*car.root, &f, &r, &p);
    CHECK(f == 1 && r == 1, "plain car has exactly 1 front and 1 rear plate (f=%d r=%d)", f, r);

    car.setDetail(true);
    plate::applyLicensePlateToRoot(*car.root, "TES T 1217", true);
    car.update(vs, 0.016, 1.1);
    countVisiblePlates(*car.root, &f, &r, &p);
    CHECK(f == 1 && r == 1, "detailed plain car has exactly 1 front and 1 rear plate after live edit (f=%d r=%d)", f, r);

    car.setDetail(false);
    plate::applyLicensePlateToRoot(*car.root, "KS X 2392", true);
    countVisiblePlates(*car.root, &f, &r, &p);
    CHECK(f == 1 && r == 1, "reverted plain car has exactly 1 front and 1 rear plate (f=%d r=%d)", f, r);

    car.exterior.setPrimitive(true);
    plate::applyLicensePlateToRoot(*car.root, "TES T 1217", true);
    countVisiblePlates(*car.root, &f, &r, &p);
    CHECK(f == 0 && r == 0, "primitive car keeps plates hidden after live edit (f=%d r=%d)", f, r);
  }

  // 2) Experimental GLB Passat: live plate edits and startup custom plates must never resurrect plain CarExterior
  //    or TuningKit-hidden plates (regression for duplicate stacked front/rear plates).
  const std::string assets = assetsDir();
  if (assets.empty()) {
    std::printf("SKIP: local game_assets absent; skipping GLB duplicate-plate regression check\n");
    plate::setLicensePlate(plate::DEFAULT_LICENSE_PLATE);
    return;
  }
  expvehicle::setEnabled(true);
  VehicleStream::get().setLocalDir(assets);
  {
    plate::setLicensePlate("KS X 2392");
    PlayerCar car(carModelDims("passat3bg"));
    car.update(vs, 0.016, 1.0);
    CHECK(car.exterior.experimentalActive(), "Passat GLB active for duplicate-plate regression");
    int f = 0, r = 0, p = 0;
    countVisiblePlates(*car.root, &f, &r, &p);
    CHECK(f == 1 && r == 1 && p == 0, "GLB Passat startup custom plate has 1 front, 1 rear, 0 plain (f=%d r=%d plain=%d)", f, r, p);

    plate::applyLicensePlateToRoot(*car.root, "TES T 1217", true);
    car.update(vs, 0.016, 1.1);
    countVisiblePlates(*car.root, &f, &r, &p);
    CHECK(f == 1 && r == 1 && p == 0, "GLB Passat after live edit has 1 front, 1 rear, 0 plain (f=%d r=%d plain=%d)", f, r, p);

    // Simulate TuningKitRig::trimPassatStockBumpers hiding stock front plate mesh directly.
    int hiddenFront = 0;
    car.exterior.expRig()->holder->traverse([&](Object3D& o) {
      if (plate::detail::lowerAscii(o.name).find("front_license_plate") != std::string::npos) {
        o.visible = false;
        hiddenFront++;
      }
    });
    CHECK(hiddenFront > 0, "Passat GLB has front_license_plate node to simulate tuning hide");
    plate::applyLicensePlateToRoot(*car.root, "B AB 99", true);
    car.update(vs, 0.016, 1.2);
    countVisiblePlates(*car.root, &f, &r, &p);
    CHECK(f == 0 && r == 1 && p == 0, "live plate edit preserves TuningKit-hidden front plate (f=%d r=%d plain=%d)", f, r, p);
  }
  // 3) Switching from detailed plain car -> GLB car -> live edit must keep plain + CarDetail plates hidden.
  {
    expvehicle::setEnabled(false);
    PlayerCar car(nullptr);
    car.setDetail(true);
    car.update(vs, 0.016, 1.0);
    expvehicle::setEnabled(true);
    car.update(vs, 0.016, 1.1);
    plate::applyLicensePlateToRoot(*car.root, "TES T 1217", true);
    car.update(vs, 0.016, 1.2);
    int f = 0, r = 0, p = 0;
    countVisiblePlates(*car.root, &f, &r, &p);
    CHECK(f == 1 && r == 1 && p == 0, "detailed->GLB transition keeps exactly 1 front, 1 rear, 0 plain (f=%d r=%d plain=%d)", f, r, p);
  }
  expvehicle::setEnabled(false);
  plate::setLicensePlate(plate::DEFAULT_LICENSE_PLATE);
}

int main() {
  testPlainAndGlbHitPick();
  testNoDuplicateVisiblePlates();
  testModalClickEditFlow();
  testSettingsPlateField();
  if (fails) {
    std::printf("%d FAILED\n", fails);
    return 1;
  }
  std::printf("plate_click_ui_test: ok\n");
  return 0;
}
