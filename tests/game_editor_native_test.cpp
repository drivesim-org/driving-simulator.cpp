// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor in the desktop and Android apps (2.5, G5 – docs/EDITOR.md 7.3): the page painted without a
 * browser (platform/native/pageview, as main_sdl.cpp shows it), and every touch going the way the SDL window
 * hands it on – to the page where the page's interface is, else to the 3D view.  On the real map:
 *
 *  - the apps offer "Edit" (before 2.5 they did not): a finger on the ground, the bar, "Edit" – the editor opens;
 *  - every icon of the editor is painted (none empty), the bar's panels open, are laid out and painted;
 *  - the 3D view's gestures on the editor's layer: two fingers pinch (zoom), move (pan) and twist (turn); the wheel
 *    zooms; the right mouse button drags the place looked at;
 *  - the road under the car: its inspector, the cross-section's strip painted, the limit a step up by a finger
 *    on "+" – the road of the world has it;
 *  - Done by fingers: the patch handed out as a file (plat::saveFile);
 *  - the patch manager: "Share" (plat::shareFile – where the device can share) and "Download".
 *
 *   tools/t.sh game_editor_native_test [folder]   – with a folder: the pictures as PNG files there
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_editor_test does).
 */
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"
#include "game/game.h"
#include "input/input.h"
#include "patch/store.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/canvas_native.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/native/pageview.h"
#include "platform/overlay.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/vehicle/index.h"
#include "ui/editor/icons.h"
#include "ui/editor/shell.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

constexpr int W = 844, H = 390;   // (a phone held sideways, as the Android app is)
std::string out;                  // where the pictures go ('' none)
dom::El canvas;

/** a finger as the SDL window hands it on: to the page if it takes it, else to the 3D view (sdl_host.cpp finger()) */
std::map<int64_t, bool> pageHas;
void finger(const char* type, int64_t id, double x, double y) {
  OverlayPointer p;
  p.type = type;
  p.id = id;
  p.x = x;
  p.y = y;
  const std::string t = type;
  if (t == "down") {
    pageHas[id] = pageview::pointer(p, false);
    if (pageHas[id]) return;
  } else if (pageHas.count(id) && pageHas[id]) {
    pageview::pointer(p, false);
    if (t == "up" || t == "cancel") pageHas.erase(id);
    return;
  }
  dom::Event e;
  e.type = t == "down" ? "pointerdown" : t == "move" ? "pointermove" : t == "up" ? "pointerup" : "pointercancel";
  e.clientX = e.offsetX = x;
  e.clientY = e.offsetY = y;
  e.pointerId = static_cast<int>(100 + id);
  e.pointerType = "touch";
  e.isPrimary = true;
  e.buttons = t == "up" || t == "cancel" ? 0 : 1;
  dom::native::dispatch(canvas, e);
  if (t == "up" || t == "cancel") pageHas.erase(id);
}

/** a mouse button, as the window hands it to the page (2.5: the right and the middle one too) */
void mouse(const char* type, int button, double x, double y) {
  OverlayPointer p;
  p.type = type;
  p.id = -1;
  p.x = x;
  p.y = y;
  p.button = button;
  pageview::pointer(p, true);
}

/** a tap on what the page shows by `sel` (and `text`): false – not shown */
/** where the page shows `sel` (and `text`) to a finger – scrolled to where it must be, as the app's script does */
bool findShown(const std::string& sel, const std::string& text, double& x, double& y) {
  int h = 0;
  for (int tries = 0; tries < 6; tries++) {
    pageview::layoutNow(W, H);
    if (pageview::find(sel, text, x, y, h)) return true;
  }
  std::printf("  not shown: %s|%s – the page:\n%s", sel.c_str(), text.c_str(), pageview::describe(160).c_str());
  return false;
}

bool tapOn(const std::string& sel, const std::string& text = "") {
  double x = 0, y = 0;
  if (!findShown(sel, text, x, y)) return false;
  finger("down", 7, x, y);
  finger("up", 7, x, y);
  return true;
}

bool shown(const std::string& sel, const std::string& text = "") {
  double x = 0, y = 0;
  return findShown(sel, text, x, y);
}

const uint8_t* px(const pageview::Picture& p, int x, int y) { return p.rgba + (static_cast<size_t>(y) * static_cast<size_t>(p.width) + static_cast<size_t>(x)) * 4; }

/** how many pixels in the box differ clearly (in brightness) from its top-left pixel – something is drawn there */
int drawnIn(const pageview::Picture& p, const dom::Rect& r) {
  const int x0 = std::max(0, static_cast<int>(r.left)), y0 = std::max(0, static_cast<int>(r.top));
  const int x1 = std::min(p.width, static_cast<int>(std::ceil(r.right()))), y1 = std::min(p.height, static_cast<int>(std::ceil(r.bottom())));
  if (x1 <= x0 || y1 <= y0) return 0;
  const uint8_t* c = px(p, x0, y0);
  const double base = (c[0] + c[1] + c[2]) / 3.0 + c[3] / 4.0;
  int n = 0;
  for (int y = y0; y < y1; y++)
    for (int x = x0; x < x1; x++) {
      const uint8_t* q = px(p, x, y);
      if (std::abs((q[0] + q[1] + q[2]) / 3.0 + q[3] / 4.0 - base) > 40) n++;
    }
  return n;
}

void save(const pageview::Picture& p, const std::string& name) {
  if (out.empty()) return;
  const Canvas c(p.width, p.height);
  ImageData d;
  d.width = p.width;
  d.height = p.height;
  d.data.assign(p.rgba, p.rgba + static_cast<size_t>(p.width) * static_cast<size_t>(p.height) * 4);
  for (size_t i = 0; i < d.data.size(); i += 4) {
    const int a = d.data[i + 3];
    if (a > 0 && a < 255)
      for (int k = 0; k < 3; k++) d.data[i + static_cast<size_t>(k)] = static_cast<uint8_t>(std::min(255, d.data[i + static_cast<size_t>(k)] * 255 / a));
  }
  c.getContext2D().putImageData(d, 0, 0);
  canvasNative::savePng(c, out + "/" + name + ".png");
  std::printf("  %s/%s.png\n", out.c_str(), name.c_str());
}

pageview::Picture paintNow(const std::string& name) {
  pageview::layoutNow(W, H);
  const pageview::Picture p = pageview::paint(W, H, 1);
  save(p, name);
  return p;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1) {
    out = argv[1];
    std::filesystem::create_directories(out);
  }
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  // (the site – its style sheets for the page's painting – and the map, as the app mounts them)
  plat::native::mount(plat::locationBase(), "web");
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(W, H, 1);
  plat::native::setLanguages({"en"});
  plat::native::setCoarsePointer(true);
  if (!plat::gl::createContext("game_editor_native_test", W, H)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::native::savedFiles.clear();
  plat::native::sharedFiles.clear();
  // (the device can share, as the Android app can: what is shared is only remembered here)
  plat::native::shareHook = [](const plat::native::SavedFile&) { return true; };

  {
    canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    canvas.id("view");
    ui.id("ui");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, W, H});
    pageview::install(canvas, plat::locationBase());
    CHECK(sdlOverlayHook && sdlOverlayPointerHook, "the page is painted natively (the app's hooks are set)");
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 60;
      game.frame(now);
      // (the window asks for the page's picture every frame)
      sdlOverlay();
    };
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
    if (game.state != "drive") return 1;
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    game.vehicle->getModelPosition(game.mpos.data());
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];

    // --- the offer: a finger on the ground, "Edit" ---
    CHECK(game.settings.editor && game.canEdit(), "the app offers the editor (2.5: no longer hidden where the page is painted natively)");
    game.cameraMode = "chase";
    for (int i = 0; i < 30; i++) picture();
    {
      // (a place of the 3D view: the first one where the bar comes – each tried is said)
      const double places[][2] = {{0.5, 0.62}, {0.5, 0.55}, {0.4, 0.7}, {0.6, 0.7}, {0.5, 0.84}};
      for (const auto& pl : places) {
        const double x = W * pl[0], y = H * pl[1];
        const int under = pageview::elementAt(x, y);
        finger("down", 1, x, y);
        const bool page = pageHas.count(1) && pageHas[1];
        // (let go at once: a picture of the page between takes long off screen, and a tap is short – TAP_MS)
        finger("up", 1, x, y);
        picture();
        const bool offered = shown(".world-tap button[data-key=editHere]", "Edit");
        std::printf("  a finger at %.0f, %.0f: %s%s%s\n", x, y, page ? "the page's (" : "the 3D view's", page ? dom::El::of(under).className().c_str() : "",
                    offered ? (page ? ") – offered" : " – offered") : (page ? ") – nothing" : " – nothing"));
        if (offered) break;
        {
          const dom::El bar = dom::body().querySelector(".world-tap");
          const dom::Rect cr = canvas.getBoundingClientRect();
          const dom::Rect br = bar ? bar.getBoundingClientRect() : dom::Rect{};
          const int at = bar ? pageview::elementAt(br.left + br.width / 2, br.top + br.height / 2) : 0;
          std::printf("    (the canvas %.0f × %.0f; the bar: %s, %.0f %.0f %.0f × %.0f, under its middle: <%s class=%s>)\n", cr.width, cr.height,
                      bar ? bar.style("display").c_str() : "none", br.left, br.top, br.width, br.height, at ? std::to_string(at).c_str() : "-",
                      at ? dom::El::of(at).className().c_str() : "-");
        }
      }
    }
    CHECK(shown(".world-tap button[data-key=editHere]", "Edit"), "a finger on the ground: \"Edit\" is offered");
    paintNow("native-offer");
    CHECK(tapOn(".world-tap button[data-key=editHere]"), "\"Edit\" tapped");
    picture();
    CHECK(game.state == "edit" && game.editorShell && game.editorShell->shown(), "the editor is open (state %s)", game.state.c_str());
    if (game.state != "edit") return 1;
    for (int i = 0; i < 30; i++) picture();
    ed::Shell& shell = *game.editorShell;
    ed::Editor& ed = *game.editor;
    ed.select(std::nullopt);
    picture();

    // --- the editor painted: its bar, every icon ---
    {
      const pageview::Picture p = paintNow("native-editor");
      const dom::Rect bar = shell.bar.getBoundingClientRect();
      CHECK(bar.width > 200 && bar.height >= 44 && bar.left >= 0 && bar.right() <= W + 0.5, "the bar is laid out inside the picture: %.0f %.0f %.0f × %.0f", bar.left, bar.top, bar.width, bar.height);
      int empty = 0, icons = 0;
      for (const dom::El& i : shell.bar.querySelectorAll(".ed-icon")) {
        const dom::Rect r = i.getBoundingClientRect();
        if (r.width <= 0 || r.height <= 0) continue;
        icons++;
        if (drawnIn(p, r) < 6) {
          empty++;
          std::printf("  the bar's icon %s is empty\n", i.dataset("icon").c_str());
        }
      }
      CHECK(icons >= 8 && empty == 0, "the bar's icons are drawn: %d of %d empty", empty, icons);
      for (const dom::El& b : shell.bar.querySelectorAll(".ed-btn")) {
        const dom::Rect r = b.getBoundingClientRect();
        if (r.width > 0) CHECK(r.height >= 43.5 && r.width >= 43.5, "a tap target of the bar ≥ 44 px: %s %.0f × %.0f", b.className().c_str(), r.width, r.height);
      }
    }
    {
      // every icon the editor has, painted (light on dark, as on its buttons)
      const dom::El sheet = dom::el("div");
      sheet.style("position", "fixed");
      sheet.style("left", "0");
      sheet.style("top", "0");
      sheet.style("zIndex", "99");
      sheet.style("display", "flex");
      sheet.style("flexWrap", "wrap");
      sheet.style("width", "600px");
      sheet.style("background", "#101820");
      sheet.style("color", "#ffffff");
      const std::vector<std::string> names = {"close", "undo", "redo", "viewTop", "viewSide", "add", "layers", "changes", "more", "select", "list", "patches", "move",
                                              "duplicate", "delete", "download", "upload", "import", "edit", "goto", "rename", "back", "left", "right", "signal", "area",
                                              "route", "note", "measure", "aerial", "snap", "fuel", "play", "pause", "up", "down", "check", "tickOff", "tickOn", "parking",
                                              "path", "brush", "share"};
      std::vector<dom::El> made;
      for (const std::string& n : names) {
        CHECK(*ed::iconPath(n) != '\0', "the icon %s exists", n.c_str());
        const dom::El i = ed::icon(n);
        i.style("margin", "4px");
        sheet.append(i);
        made.push_back(i);
      }
      shell.root.append(sheet);
      const pageview::Picture p = paintNow("native-icons");
      int empty = 0;
      for (size_t k = 0; k < made.size(); k++) {
        const dom::Rect r = made[k].getBoundingClientRect();
        if (r.width < 20 || drawnIn(p, r) < 6) {
          empty++;
          std::printf("  the icon %s is empty (%.0f × %.0f, %d pixels)\n", names[k].c_str(), r.width, r.height, drawnIn(p, r));
        }
      }
      CHECK(empty == 0, "every icon of the editor is painted: %d empty", empty);
      sheet.remove();
    }

    // --- the bar's panels, opened by a finger: laid out and painted ---
    for (const char* which : {"select", "add", "list", "layers", "changes", "more"}) {
      const dom::El b = std::string(which) == "select" ? shell.selectBtn : std::string(which) == "add" ? shell.addBtn : std::string(which) == "list" ? shell.listBtn
                      : std::string(which) == "layers"  ? shell.layersBtn : std::string(which) == "changes" ? shell.changesBtn : shell.moreBtn;
      const dom::Rect br = b.getBoundingClientRect();
      finger("down", 3, br.left + br.width / 2, br.top + br.height / 2);
      finger("up", 3, br.left + br.width / 2, br.top + br.height / 2);
      picture();
      const pageview::Picture p = paintNow(std::string("native-panel-") + which);
      const dom::Rect r = shell.panel.getBoundingClientRect();
      CHECK(!shell.panel.hidden() && r.height > 40 && r.width > 150, "the panel %s is open and laid out: %.0f × %.0f", which, r.width, r.height);
      CHECK(r.left >= -0.5 && r.right() <= W + 0.5 && r.top >= -0.5, "the panel %s is inside the picture", which);
      CHECK(drawnIn(p, r) > 200, "the panel %s is painted (%d pixels)", which, drawnIn(p, r));
      // (closed by the same button)
      finger("down", 3, br.left + br.width / 2, br.top + br.height / 2);
      finger("up", 3, br.left + br.width / 2, br.top + br.height / 2);
      picture();
      CHECK(shell.panel.hidden(), "the panel %s closed again", which);
    }

    // --- the 3D view's gestures, on the editor's layer ---
    {
      shell.view.setTop(false);
      picture();
      // (2.6: what lies under the fingers – a first-use card of the editor (lane s) must not take the view's gestures)
      {
        const dom::Rect cr = shell.cards.getBoundingClientRect();
        std::printf("native-editor: card %s, its box %.0f,%.0f %.0fx%.0f\n", shell.cards.hidden() ? "hidden" : "shown", cr.left, cr.top, cr.width, cr.height);
        for (const auto& [x, y] : std::vector<std::pair<double, double>>{{300, 200}, {544, 200}, {422, 200}, {549, 290}})
          {
            const dom::El e = dom::El::of(pageview::elementAt(x, y));
            std::printf("native-editor: at %.0f,%.0f: %s%s\n", x, y, e ? ("<" + e.className() + ">").c_str() : "(the 3D view)", e && shell.cards.contains(e) ? " – inside the card" : "");
          }
      }
      // the card no wider than its text allows (420 px), and closed by its OK as a user does
      if (!shell.cards.hidden()) {
        const dom::Rect cr = shell.cards.querySelector(".ed-card").getBoundingClientRect();
        {
          std::istringstream lines(pageview::describe(4000));
          for (std::string line; std::getline(lines, line);)
            if (line.find("ed-card") != std::string::npos) std::printf("native-editor: %s\n", line.c_str());
        }
        CHECK(cr.width <= 421, "the first-use card is at most 420 px wide (%.0f): the view stays free beside it", cr.width);
        const dom::El ok = shell.cards.querySelector(".ed-card-ok");
        const dom::Rect okr = ok.getBoundingClientRect();
        finger("down", 3, okr.left + okr.width / 2, okr.top + okr.height / 2);
        finger("up", 3, okr.left + okr.width / 2, okr.top + okr.height / 2);
        picture();
        CHECK(shell.cards.hidden(), "the first-use card closed by its OK");
      }
      const double yaw0 = shell.view.yaw, dist0 = shell.view.dist;
      // two fingers: the second turns round the first and moves away from it
      finger("down", 11, 300, 200);
      finger("down", 12, 544, 200);
      for (int k = 1; k <= 10; k++) {
        finger("move", 12, 544 + k * 0.5, 200 + k * 9);
        picture();
      }
      finger("up", 12, 549, 290);
      finger("up", 11, 300, 200);
      picture();
      const double turned = shell.view.yaw - yaw0;
      CHECK(std::abs(turned - std::atan2(90, 249)) < 0.05, "two fingers twisted: the view turned with them (%.3f rad, the fingers %.3f)", turned, std::atan2(90, 249));
      CHECK(shell.view.dist < dist0, "… and moved apart: zoomed in (%.1f → %.1f)", dist0, shell.view.dist);
      const double dist1 = shell.view.dist;
      CHECK(pageview::wheel(422, 200, 0, 300), "the wheel over the editor's layer is the page's");
      CHECK(shell.view.dist > dist1, "the wheel zooms out (%.1f → %.1f)", dist1, shell.view.dist);
      // the right mouse button drags the place looked at (2.5: the window hands it to the page)
      const double x0 = shell.view.x, z0 = shell.view.z, yaw1 = shell.view.yaw;
      mouse("down", 2, 400, 200);
      for (int k = 1; k <= 8; k++) mouse("move", 2, 400 + k * 10, 200 + k * 6);
      mouse("up", 2, 480, 248);
      picture();
      CHECK(std::hypot(shell.view.x - x0, shell.view.z - z0) > 1 && shell.view.yaw == yaw1, "the right button moved the place looked at (%.1f m), not the view's turn", std::hypot(shell.view.x - x0, shell.view.z - z0));
      // one finger turns round the place (orbit), as before
      const double yaw2 = shell.view.yaw;
      finger("down", 13, 400, 200);
      for (int k = 1; k <= 8; k++) finger("move", 13, 400 + k * 12, 200);
      finger("up", 13, 496, 200);
      picture();
      CHECK(shell.view.yaw != yaw2 && !ed.selected, "a finger's drag turns the view and selects nothing");
    }

    // --- the road under the car: its inspector, the strip, the limit a step up by a finger ---
    {
      SurfaceHit hit;
      const bool on = game.app.world->locate(carX, carZ, carY, 15, hit) && hit.edge;
      CHECK(on, "the car stands on a road");
      if (on) {
        const int road = hit.edge->id;
        const double before = hit.edge->maxF;
        ed.select(ed::edgeThing(*hit.edge, carX, carY, carZ));
        for (int i = 0; i < 5; i++) picture();
        const pageview::Picture p = paintNow("native-road");
        const dom::Rect ir = shell.inspector.getBoundingClientRect();
        CHECK(!shell.inspector.hidden() && ir.width > 150 && ir.height > 60, "the road's inspector is laid out: %.0f × %.0f", ir.width, ir.height);
        CHECK(drawnIn(p, ir) > 400, "… and painted");
        if (const dom::El bands = shell.inspector.querySelector(".ed-sec-bands")) {
          const dom::Rect r = bands.getBoundingClientRect();
          if (r.height > 0) CHECK(drawnIn(p, r) > 50, "the cross-section's strip is painted (%.0f × %.0f)", r.width, r.height);
        }
        CHECK(shown(".ed-row[data-key=mf] .ed-step", "+"), "the limit's \"+\" is shown");
        CHECK(tapOn(".ed-row[data-key=mf] .ed-step", "+"), "\"+\" tapped");
        const double want = std::min(130.0, before + 10);
        for (int i = 0; i < 2000 && (ed.netBusy > 0 || game.app.world->edges[road]->maxF != want); i++) picture();
        plat::native::wait(ed.settled());
        CHECK(game.app.world->edges[road]->maxF == want, "the road of the world has the limit a step up: %.0f → %.0f", before, game.app.world->edges[road]->maxF);
        paintNow("native-road-changed");
      }
    }

    // --- a traffic light near: its programme's timeline painted ---
    if (ed.selectSignalNear(carX, carZ, 400)) {
      for (int i = 0; i < 5; i++) picture();
      const pageview::Picture p = paintNow("native-signal");
      const dom::El strip = shell.inspector.querySelector(".ed-sig-strip");
      CHECK(strip, "the programme's timeline is there");
      if (strip) {
        const dom::Rect r = strip.getBoundingClientRect();
        CHECK(r.width > 100 && r.height > 10 && drawnIn(p, r) > 100, "… laid out and painted: %.0f × %.0f, %d pixels", r.width, r.height, drawnIn(p, r));
      }
      ed.select(std::nullopt);
      picture();
    } else {
      std::printf("  (no traffic light within 400 m)\n");
    }

    // --- Done, by fingers ---
    {
      CHECK(!shell.doneBtn.disabled() && tapOn(".ed-bar .ed-done"), "Done tapped");
      picture();
      CHECK(shown(".ed-dialog .ed-done"), "Done asks");
      paintNow("native-done");
      CHECK(tapOn(".ed-dialog .ed-done"), "… and is answered");
      for (int i = 0; i < 10; i++) picture();
      CHECK(game.state == "drive" && game.input->enabled, "the drive goes on (state %s)", game.state.c_str());
      CHECK(plat::native::savedFiles.size() == 1 && plat::native::savedFiles[0].name.find(".fspatch") != std::string::npos, "the patch was handed out as a file");
      CHECK(game.patchStore && game.patchStore->list.size() == 1, "and kept on the device");
    }

    // --- the patch manager: share and download ---
    {
      game.enterEditor(carX, carY, carZ);
      for (int i = 0; i < 5; i++) picture();
      CHECK(game.state == "edit", "the editor open again");
      const dom::Rect mr = shell.moreBtn.getBoundingClientRect();
      finger("down", 4, mr.left + mr.width / 2, mr.top + mr.height / 2);
      finger("up", 4, mr.left + mr.width / 2, mr.top + mr.height / 2);
      picture();
      CHECK(tapOn(".ed-more-patches"), "the patch manager opened by fingers");
      picture();
      paintNow("native-patches");
      CHECK(plat::canShareFiles() && tapOn(".ed-share"), "\"Share\" is offered where the device can share, and tapped");
      CHECK(plat::native::sharedFiles.size() == 1 && plat::native::sharedFiles[0].name.find(".fspatch") != std::string::npos, "the patch went to the share sheet");
      CHECK(tapOn(".ed-export"), "\"Download\" tapped");
      CHECK(plat::native::savedFiles.size() == 2, "the patch was handed out again");
    }
    pageview::uninstall();
  }
  plat::native::shareHook = nullptr;
  // (the device is left as it was found)
  plat::localStorage().removeItem(ed::SESSION_KEY);
  {
    patch::PatchStore store;
    while (!store.list.empty()) store.remove(store.list[0].id);
  }
  if (failures) {
    std::printf("game_editor_native_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_editor_native_test: ok");
  return 0;
}
