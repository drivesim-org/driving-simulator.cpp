// LINK: ui game sim render i18n audio input engine world worldgen core platform geo reality editor patch net
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Unit tests for DriveSim 3.0.0 Free Mouse-Look, Hold-Alt cursor release state
 * machine, settings persistence + HUD toggle, and the 5 new Input::Walk fields.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "game/settings.h"
#include "i18n/index.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/native/sensors_native.h"
#include "platform/plat.h"
#include "ui/hud.h"
#include "world/world.h"

using namespace fs;

namespace {

bool near(double a, double b, double eps = 1e-6) { return std::abs(a - b) < eps; }

void test(const char* name) { std::printf("  %s\n", name); }

dom::El makePage(std::vector<bool>* lockLog = nullptr) {
  dom::native::setPointerLockHook(nullptr);
  dom::native::reset();
  plat::native::resetSensors();
  plat::native::manualClock(true);
  plat::native::setCoarsePointer(false);
  plat::native::setViewport(1280, 720);
  if (lockLog) {
    lockLog->clear();
    dom::native::setPointerLockHook([lockLog](bool locked) {
      lockLog->push_back(locked);
      return true;
    });
  }
  dom::El canvas = dom::el("canvas");
  dom::body().append(canvas);
  return canvas;
}

dom::Event makePointer(const std::string& type, int button, int buttons, double mx = 0, double my = 0, bool alt = false) {
  dom::Event e;
  e.type = type;
  e.pointerType = "mouse";
  e.pointerId = 1;
  e.clientX = 640;
  e.clientY = 360;
  e.button = button;
  e.buttons = buttons;
  e.movementX = mx;
  e.movementY = my;
  e.altKey = alt;
  return e;
}

void send(const dom::El& to, dom::Event e) { dom::native::dispatch(to, e); }

void mouseMove(const dom::El& canvas, double dx, double dy, int buttons = 0, bool alt = false) {
  send(canvas, makePointer("pointermove", 0, buttons, dx, dy, alt));
}

void mouseDown(const dom::El& canvas, int button, int buttons, bool alt = false) {
  send(canvas, makePointer("pointerdown", button, buttons, 0, 0, alt));
}

void mouseUp(const dom::El& canvas, int button, int buttons, bool alt = false) {
  send(canvas, makePointer("pointerup", button, buttons, 0, 0, alt));
}

void wheel(const dom::El& canvas, double deltaY, bool alt = false) {
  dom::Event e;
  e.type = "wheel";
  e.pointerType = "mouse";
  e.deltaY = deltaY;
  e.altKey = alt;
  send(canvas, e);
}

void keyDown(const std::string& code, bool alt = false) {
  dom::Event e;
  e.type = "keydown";
  e.code = code;
  e.altKey = alt || code == "AltLeft" || code == "AltRight";
  send(dom::body(), e);
}

void keyUp(const std::string& code) {
  dom::Event e;
  e.type = "keyup";
  e.code = code;
  send(dom::body(), e);
}

void frames(Input& input, int n, double speed = 0, double dt = 1.0 / 60) {
  for (int i = 0; i < n; i++) input.update(dt, speed, 0);
}

void testOffPreservesLegacyBehavior() {
  test("freeMouseLook OFF preserves LMB-drag camera behavior and never locks pointer");
  std::vector<bool> lockLog;
  dom::El canvas = makePage(&lockLog);
  Settings settings;
  assert(!settings.freeMouseLook);
  Input input(canvas, settings);
  input.setFreeMouseLook(false, true);

  assert(!input.freeMouseLookActive());
  assert(!input.pointerLocked());
  assert(!dom::pointerLockElement());
  assert(lockLog.empty());

  // Moving mouse without LMB does not rotate cockpit or freeCam
  mouseMove(canvas, -120, 60);
  frames(input, 30);
  assert(near(input.c.lookYaw, 0) && near(input.c.lookPitch, 0));

  // LMB drag still works identically
  mouseDown(canvas, 0, 1);
  mouseMove(canvas, -100, 50, 1);
  mouseUp(canvas, 0, 0);
  frames(input, 45);
  assert(near(input.c.lookYaw, 0.5) && near(input.c.lookPitch, -0.2));
  assert(lockLog.empty());
}

void testFreeMouseLookRotatesAllCameraModes() {
  test("freeMouseLook ON rotates cockpit, orbit/chase, and on-foot/freeCam without holding LMB");
  std::vector<bool> lockLog;
  dom::El canvas = makePage(&lockLog);
  Settings settings;
  settings.freeMouseLook = true;
  Input input(canvas, settings);
  input.setFreeMouseLook(true, true);

  assert(input.freeMouseLookActive());
  assert(input.pointerLocked());
  assert(dom::pointerLockElement() == canvas);
  assert(lockLog.size() == 1 && lockLog.back() == true);

  // 1) Cockpit mode (orbit=false, freeCam=false): no LMB needed
  mouseMove(canvas, -100, 50, 0);
  frames(input, 45);
  assert(near(input.c.lookYaw, 0.5) && near(input.c.lookPitch, -0.2));

  // Respects invertLookY
  settings.invertLookY = true;
  mouseMove(canvas, 0, 50, 0);
  frames(input, 45);
  assert(near(input.c.lookPitch, 0.0));
  settings.invertLookY = false;

  // 2) Chase / Orbit mode (orbit=true): no LMB needed
  input.resetLook(true, false);
  mouseMove(canvas, 80, -25, 0);
  frames(input, 45);
  assert(near(input.c.lookYaw, -0.4) && near(input.c.lookPitch, 0.1));

  // 3) On-foot / FreeCam (freeCam=true): populates cam.yaw and cam.pitch without LMB
  input.resetLook(false, true);
  mouseMove(canvas, -60, 40, 0);
  {
    const Input::Cam& cam = input.takeCam();
    assert(near(cam.yaw, 0.3) && near(cam.pitch, -0.16));
    assert(near(cam.right, 0) && near(cam.fwd, 0));
  }

  // Holding RMB while moving mouse in Free Mouse-Look + freeCam rotates view (for focusZoom) instead of panning
  mouseDown(canvas, 2, 2);
  mouseMove(canvas, -40, 20, 2);
  mouseUp(canvas, 2, 0);
  {
    const Input::Cam& cam = input.takeCam();
    assert(near(cam.yaw, 0.2) && near(cam.pitch, -0.08));
    assert(near(cam.right, 0) && near(cam.fwd, 0));
  }
}

void testAltReleaseAndSpikeSuppression() {
  test("holding Alt unlocks cursor & freezes camera; releasing Alt re-locks and discards jump spike");
  std::vector<bool> lockLog;
  dom::El canvas = makePage(&lockLog);
  Settings settings;
  settings.freeMouseLook = true;
  Input input(canvas, settings);
  input.setFreeMouseLook(true, true);
  assert(input.pointerLocked());

  // Initial look angle
  mouseMove(canvas, -100, 25, 0);
  frames(input, 45);
  const double yawBefore = input.c.lookYaw;
  const double pitchBefore = input.c.lookPitch;
  assert(near(yawBefore, 0.5) && near(pitchBefore, -0.1));

  // Hold AltLeft -> pointer lock IMMEDIATELY released, cursor free, camera frozen
  keyDown("AltLeft");
  assert(input.altCursorHeld());
  assert(!input.freeMouseLookActive());
  assert(!input.pointerLocked());
  assert(!dom::pointerLockElement());
  assert(lockLog.size() == 2 && lockLog.back() == false);

  // Moving mouse & clicking/double-clicking while Alt held does NOT rotate or reset camera
  mouseMove(canvas, 400, -200, 0, true);
  mouseDown(canvas, 0, 1, true);
  mouseMove(canvas, -300, 150, 1, true);
  mouseUp(canvas, 0, 0, true);
  dom::native::dispatch(canvas, "dblclick");
  frames(input, 45);
  assert(near(input.c.lookYaw, yawBefore) && near(input.c.lookPitch, pitchBefore));
  assert(!input.pointerLocked());

  // Also test on-foot freeCam freeze while Alt held
  input.resetLook(false, true);
  mouseMove(canvas, 250, -180, 0, true);
  {
    const Input::Cam& cam = input.takeCam();
    assert(near(cam.yaw, 0) && near(cam.pitch, 0) && !cam.reset);
  }

  // Pressing AltRight as well, then releasing only AltLeft -> still unlocked & frozen
  keyDown("AltRight");
  keyUp("AltLeft");
  assert(input.altCursorHeld());
  assert(!input.pointerLocked());
  mouseMove(canvas, 120, 80, 0, true);
  assert(near(input.takeCam().yaw, 0));

  // Release AltRight -> re-locks immediately
  keyUp("AltRight");
  assert(!input.altCursorHeld());
  assert(input.freeMouseLookActive());
  assert(input.pointerLocked());
  assert(dom::pointerLockElement() == canvas);
  assert(lockLog.size() == 3 && lockLog.back() == true);

  // FIRST mouse move after Alt release (cursor recenter spike) MUST be discarded!
  mouseMove(canvas, 650, -420, 0);
  {
    const Input::Cam& cam = input.takeCam();
    assert(near(cam.yaw, 0) && near(cam.pitch, 0));
  }

  // SECOND mouse move after Alt release smoothly rotates camera
  mouseMove(canvas, -40, 25, 0);
  {
    const Input::Cam& cam = input.takeCam();
    assert(near(cam.yaw, 0.2) && near(cam.pitch, -0.1));
  }
}

void testOverlayEscapeAndBlurAutoRelease() {
  test("Esc, overlay/menu/editor open, enabled=false, and window blur release pointer lock immediately");
  std::vector<bool> lockLog;
  dom::El canvas = makePage(&lockLog);
  Settings settings;
  settings.freeMouseLook = true;
  Input input(canvas, settings);
  std::vector<std::string> actions;
  input.onAction([&actions](const Action& a) { actions.push_back(a); });

  input.setFreeMouseLook(true, true);
  assert(input.pointerLocked());

  // 1) Pressing Esc immediately releases pointer lock and fires pause
  keyDown("Escape");
  keyUp("Escape");
  assert(!input.pointerLocked());
  assert(!dom::pointerLockElement());
  assert(!input.freeMouseLookActive());
  assert(actions.size() == 1 && actions.back() == "pause");
  // Update does not re-lock until user clicks canvas or overlay closes
  frames(input, 10);
  assert(!input.pointerLocked());
  mouseMove(canvas, -100, 0);
  frames(input, 20);
  assert(near(input.c.lookYaw, 0));

  // Clicking canvas re-engages lock smoothly (and suppresses first jump delta)
  mouseDown(canvas, 0, 1);
  mouseUp(canvas, 0, 0);
  assert(input.pointerLocked());
  mouseMove(canvas, 500, -300);  // discarded jump delta
  frames(input, 20);
  assert(near(input.c.lookYaw, 0));
  mouseMove(canvas, -50, 0);     // real rotation
  frames(input, 30);
  assert(near(input.c.lookYaw, 0.25));

  // 2) Opening overlay / menu / editor / health panel (active=false) immediately releases lock
  input.setFreeMouseLook(true, false);
  assert(!input.pointerLocked());
  assert(!input.freeMouseLookActive());
  mouseMove(canvas, -200, 100);
  frames(input, 30);
  assert(near(input.c.lookYaw, 0.25));

  // Closing overlay (active=true) re-locks cleanly without delta spike
  input.setFreeMouseLook(true, true);
  assert(input.pointerLocked());
  mouseMove(canvas, 450, -250);  // discarded
  frames(input, 30);
  assert(near(input.c.lookYaw, 0.25));
  mouseMove(canvas, -50, 0);     // applied
  frames(input, 30);
  assert(near(input.c.lookYaw, 0.5));

  // 3) input.enabled = false + update() immediately releases lock
  input.enabled = false;
  input.update(1.0 / 60, 0, 0);
  assert(!input.pointerLocked());
  input.enabled = true;
  input.update(1.0 / 60, 0, 0);
  assert(input.pointerLocked());

  // 4) Window blur immediately releases lock; focus restores without spike
  dom::native::dispatch(dom::window(), "blur");
  assert(!input.pointerLocked());
  assert(!input.freeMouseLookActive());
  mouseMove(canvas, -200, 0);
  frames(input, 20);
  assert(near(input.c.lookYaw, 0.5));

  dom::native::dispatch(dom::window(), "focus");
  assert(input.pointerLocked());
  mouseMove(canvas, 600, 0);  // discarded jump delta
  frames(input, 20);
  assert(near(input.c.lookYaw, 0.5));

  // 5) Turning setting OFF immediately releases lock
  input.setFreeMouseLook(false, true);
  assert(!input.pointerLocked());
  assert(!input.freeMouseLookActive());
}

void testWalkInputNewFields() {
  test("Input::walkInput wires jump, crouch, slow (KeyZ, NOT Alt), focusZoom, and paceDelta");
  dom::El canvas = makePage();
  Settings settings;
  Input input(canvas, settings);
  input.resetLook(false, true);

  // Clean baseline
  {
    const Input::Walk w = input.walkInput("classic");
    assert(!w.jump && !w.crouch && !w.slow && !w.focusZoom && near(w.paceDelta, 0));
  }

  // Keyboard: Space -> jump, KeyC -> crouch, KeyZ -> slow
  keyDown("Space");
  keyDown("KeyC");
  keyDown("KeyZ");
  {
    const Input::Walk w = input.walkInput("classic");
    assert(w.jump && w.crouch && w.slow);
  }
  keyUp("Space");
  keyUp("KeyC");
  keyUp("KeyZ");

  // ControlLeft -> crouch
  keyDown("ControlLeft");
  assert(input.walkInput("classic").crouch);
  keyUp("ControlLeft");
  assert(!input.walkInput("classic").crouch);

  // Alt is NEVER slow (reserved for Free Mouse-Look cursor release)
  keyDown("AltLeft");
  {
    const Input::Walk w = input.walkInput("classic");
    assert(!w.slow && !w.jump && !w.crouch && !w.focusZoom);
  }
  keyUp("AltLeft");

  // Right mouse button -> focusZoom when !altHeld, suppressed when Alt held
  mouseDown(canvas, 2, 2);
  assert(input.walkInput("classic").focusZoom);
  keyDown("AltLeft");
  assert(!input.walkInput("classic").focusZoom);
  keyUp("AltLeft");
  // Alt press clears rmbDown_ for safety; pressing RMB again re-engages focusZoom
  mouseDown(canvas, 2, 2);
  assert(input.walkInput("classic").focusZoom);
  mouseUp(canvas, 2, 0);
  assert(!input.walkInput("classic").focusZoom);

  // Mouse-wheel paceDelta accumulates and resets on each walkInput() read
  wheel(canvas, -100);  // scroll up -> +1.0
  wheel(canvas, -50);   // scroll up -> +0.5
  wheel(canvas, 50);    // scroll down -> -0.5 => total +1.0
  {
    const Input::Walk w1 = input.walkInput("classic");
    assert(near(w1.paceDelta, 1.0));
    // Immediately reset on next read
    const Input::Walk w2 = input.walkInput("classic");
    assert(near(w2.paceDelta, 0.0));
  }
  // Wheel while Alt held does not affect paceDelta
  keyDown("AltLeft");
  wheel(canvas, -100, true);
  keyUp("AltLeft");
  assert(near(input.walkInput("classic").paceDelta, 0.0));

  // Gamepad: A (button 0) -> jump, B (button 1) -> crouch, LT (button 6 or axis 4) -> focusZoom
  plat::GamepadState pad = plat::native::gamepad("Xbox Controller", "standard", 6, 17);
  pad.buttons[0] = {true, 1.0};
  pad.buttons[1] = {true, 1.0};
  pad.buttons[6] = {true, 0.8};
  plat::native::setGamepads({pad});
  {
    const Input::Walk w = input.walkInput("classic");
    assert(w.jump && w.crouch && w.focusZoom);
  }
  pad.buttons[0] = {false, 0.0};
  pad.buttons[1] = {false, 0.0};
  pad.buttons[6] = {false, 0.0};
  pad.axes[4] = 0.6;  // LT analog axis fallback
  plat::native::setGamepads({pad});
  {
    const Input::Walk w = input.walkInput("classic");
    assert(!w.jump && !w.crouch && w.focusZoom);
  }
  plat::native::setGamepads({});
}

void testSettingsAndHudToggle() {
  test("Settings::freeMouseLook serialization, reset, i18n, and HUD Settings toggle");
  dom::native::setPointerLockHook(nullptr);
  dom::native::reset();
  plat::native::setLanguages({"en-GB", "en"});
  plat::localStorage().removeItem("fahrsim-baunatal.settings.v2");
  plat::localStorage().removeItem("fahrsim-baunatal.settings.v1");

  Settings s = loadSettings();
  assert(!s.freeMouseLook);
  s.freeMouseLook = true;
  assert(saveSettings(s));
  const Settings loaded = loadSettings();
  assert(loaded.freeMouseLook);
  assert(loaded.unknown.empty());
  assert(!resetSettings(loaded).freeMouseLook);

  // Verify EN and DE i18n strings exist
  assert(tr("freeMouseLook", "en") != "freeMouseLook");
  assert(tr("freeMouseLookHint", "en") != "freeMouseLookHint");
  assert(tr("freeMouseLook", "de") != "freeMouseLook");
  assert(tr("freeMouseLookHint", "de") != "freeMouseLookHint");

  // Verify HUD Settings panel contains the Free Mouse-Look toggle and updates settings
  dom::El ui = dom::el("div");
  dom::body().append(ui);
  WorldJson wj;
  World world(wj);
  Settings uiSettings;
  uiSettings.lang = "en";
  uiSettings.freeMouseLook = false;
  Hud hud(ui, uiSettings, world);
  bool changed = false;
  hud.onSettingsChanged = [&changed] { changed = true; };
  hud.showSettings([] {});

  dom::El lbl = dom::native::find(ui, tr("freeMouseLook", "en"), "label");
  assert(static_cast<bool>(lbl));
  dom::El row = lbl.hasClass("row") ? lbl : lbl.parentElement();
  assert(static_cast<bool>(row));
  assert(row.get("title") == tr("freeMouseLookHint", "en"));
  dom::El cb = row.querySelector("input");
  assert(static_cast<bool>(cb));
  assert(!cb.checked());
  cb.click();
  assert(cb.checked());
  assert(uiSettings.freeMouseLook);
  assert(changed);
  assert(loadSettings().freeMouseLook);
}

}  // namespace

int main() {
  testOffPreservesLegacyBehavior();
  testFreeMouseLookRotatesAllCameraModes();
  testAltReleaseAndSpikeSuppression();
  testOverlayEscapeAndBlurAutoRelease();
  testWalkInputNewFields();
  testSettingsAndHudToggle();
  dom::native::setPointerLockHook(nullptr);
  std::printf("mouselook_test: ok\n");
  return 0;
}
