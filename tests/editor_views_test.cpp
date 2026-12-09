// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 4: "Save camera position. If i want to screenshot sometimes progress of building scene, i
 * want my camera on the same place where previous screenshot was."), on the test town as a map in pieces:
 *
 *  - the editor's camera: the fly and the walk camera of docs/EDITOR.md 4.2 – the eye stays where it is when the
 *    camera changes, looks round, moves, keeps above the ground; a view taken of the camera and put back gives
 *    the same eye and direction, in all four cameras;
 *  - saved views (src/editor/tools/views.*): saved in the patch (one step, undone), on the device, overwritten,
 *    put in order, deleted; they are in the finished patch and there again when the map is loaded with it;
 *  - the PNG writer (src/platform/pngwrite.*): a picture written and read back is the same picture;
 *  - the screen (src/ui/editor/views.*): the panel "Views" of More and of the bar's camera – a name typed and the
 *    view saved, the camera's choices, "go there", the picture of a view handed out as a file named after it, all
 *    views' pictures, "Compare" laying the last picture over the live one, up / down, overwrite, delete.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/camera.h"
#include "editor/editor.h"
#include "editor/tools/views.h"
#include "editor_townmap.h"
#include "engine/engine.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/pngwrite.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
#include "ui/editor/views.h"

using namespace fs;
using namespace fs::ed;
using dom::El;
using edtest::TownMap;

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

void forget() {
  edtest::forgetDevice();
  plat::localStorage().removeItem("fs.ed.views");
}

void eyeOf(const EditCamera& c, double e[3]) { c.eye(e[0], e[1], e[2]); }

void cameras() {
  const auto ground = [](double, double) { return 100.0; };
  EditCamera c;
  c.lookAt(100, 100, 100, 100, 140, 160);
  c.settle(ground);
  double before[3], after[3];
  eyeOf(c, before);
  CHECK(std::string(c.mode()) == "orbit", "it begins as %s", c.mode());
  // into the fly camera: the eye stays; it looks round from there
  c.setMode("fly");
  eyeOf(c, after);
  CHECK(c.fly && !c.walk && !c.top && std::string(c.mode()) == "fly", "the fly camera: %s", c.mode());
  CHECK(std::hypot(after[0] - before[0], after[1] - before[1], after[2] - before[2]) < 1e-6, "the eye moved %.3f m going into the fly camera", std::hypot(after[0] - before[0], after[2] - before[2]));
  const double yaw0 = c.yaw, pitch0 = c.pitch;
  c.drag(0.1, 0.05, 2);
  eyeOf(c, after);
  CHECK(std::hypot(after[0] - before[0], after[1] - before[1], after[2] - before[2]) < 1e-6 && c.yaw != yaw0 && c.pitch < pitch0, "a drag looks round from where the eye is (moved %.3f m)", std::hypot(after[0] - before[0], after[2] - before[2]));
  // (it can look up – the orbit camera cannot)
  for (int i = 0; i < 20; i++) c.drag(0, 0.1, 2);
  CHECK(c.pitch < -0.5 && c.pitch >= -1.3, "the fly camera looks up: pitch %.2f", c.pitch);
  // forwards: the eye goes the way it looks; sideways and up with two fingers
  c.setEye(100, 130, 160, 0, 0);
  c.zoom(0.8);
  eyeOf(c, after);
  CHECK(after[2] < 160 - 1 && std::abs(after[0] - 100) < 1e-6 && std::abs(after[1] - 130) < 1e-6, "a pinch flies forwards (north): to %.1f, %.1f, %.1f", after[0], after[1], after[2]);
  c.setEye(100, 130, 160, 0, 0);
  c.pan(0.1, 0.1);
  eyeOf(c, after);
  CHECK(after[0] < 100 && after[1] > 130 && std::abs(after[2] - 160) < 1e-6, "two fingers move the eye sideways and up: %.1f, %.1f, %.1f", after[0], after[1], after[2]);
  // never under the ground
  c.setEye(100, 90, 160, 0, 0.2);
  c.settle(ground);
  eyeOf(c, after);
  CHECK(after[1] >= 100.5, "the flying eye under the ground: %.1f", after[1]);
  // the walk camera: a person's height above the ground, moving over it
  c.setMode("walk");
  c.settle(ground);
  eyeOf(c, after);
  CHECK(c.walk && std::abs(after[1] - (100 + EditCamera::EYE_HEIGHT)) < 1e-6, "the walking eye at %.2f m above the ground", after[1] - 100);
  c.setEye(after[0], after[1], after[2], 0, -0.3);
  c.zoom(0.8);
  c.settle(ground);
  double walked[3];
  eyeOf(c, walked);
  CHECK(walked[2] < after[2] - 1 && std::abs(walked[1] - after[1]) < 1e-6, "walking forwards keeps to the ground: %.2f → %.2f", after[1], walked[1]);
  // back to the top view and the orbit: a place on the ground again
  c.setMode("top");
  CHECK(c.top && !c.fly && !c.walk, "the top view");
  c.setMode("orbit");
  c.settle(ground);
  CHECK(!c.top && !c.fly && c.y == 100 && c.pitch >= 0.12, "the orbit camera looks at the ground again (y %.1f, pitch %.2f)", c.y, c.pitch);

  // a view of the camera, put into another camera: the same eye, the same direction – in every mode
  for (const char* mode : {"orbit", "top", "fly", "walk"}) {
    EditCamera a;
    a.lookAt(120, 100, 80, 150, 130, 120);
    a.setMode(mode);
    if (a.fly) a.drag(0.07, 0.03, 2);
    a.settle(ground);
    const SavedView v = viewOfCamera(a, " Corner \n house ");
    SavedView read;
    CHECK(v.name == "Corner   house" && viewOf(viewJson(v), read) == false, "a view without an id is none (\"%s\")", v.name.c_str());
    SavedView withId = v;
    withId.id = "v-test";
    CHECK(viewOf(viewJson(withId), read) && read.mode == mode && read.name == v.name, "the view written and read: %s", read.mode.c_str());
    EditCamera b;
    cameraToView(b, read);
    double ea[3], eb[3];
    eyeOf(a, ea);
    eyeOf(b, eb);
    const double off = std::hypot(ea[0] - eb[0], ea[1] - eb[1], ea[2] - eb[2]);
    const double looked = std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
    CHECK(off < 0.02 && looked < 0.1 && std::string(b.mode()) == mode && std::abs(a.fov() - b.fov()) < 1e-9, "%s: the eye %.3f m off, the place looked at %.3f m off (%s)", mode, off, looked, b.mode());
  }
  CHECK(viewFileName(SavedView{.id = "v-1", .name = "Haus Nr. 5 / Ecke"}) == "view-Haus-Nr-5-Ecke.png" && viewFileName(SavedView{.id = "v-2", .name = "…"}).rfind("view-", 0) == 0, "a view's file: %s",
        viewFileName(SavedView{.id = "v-1", .name = "Haus Nr. 5 / Ecke"}).c_str());
}

void views() {
  forget();
  patch::PatchStore store;
  std::string kept;
  {
    TownMap m;
    Editor ed(m.host(&store));
    EditCamera cam;
    cam.lookAt(100, 100, 100, 130, 140, 150);
    CHECK(allViews(ed).empty() && saveView(ed, viewOfCamera(cam, "  ")).empty(), "no views; none without a name");
    const std::string a = saveView(ed, viewOfCamera(cam, "Crossing"));
    CHECK(!a.empty() && a.rfind("v-", 0) == 0 && allViews(ed).size() == 1 && static_cast<int>(ed.session.cursor) == 1, "a view saved in the patch: one step (%d)", static_cast<int>(ed.session.cursor));
    cam.setMode("fly");
    cam.drag(0.2, 0, 2);
    SavedView second = viewOfCamera(cam, "From the roof");
    second.hour = 18.5;
    const std::string b = saveView(ed, second);
    SavedView mine = viewOfCamera(cam, "Only mine");
    mine.device = true;
    const std::string c = saveView(ed, mine);
    std::vector<SavedView> list = allViews(ed);
    CHECK(list.size() == 3 && list[0].id == a && list[1].id == b && list[2].id == c && list[1].hour == 18.5 && list[1].mode == "fly" && list[2].device && !list[0].device && list[0].p == ed.session.id + ":" + list[0].p.substr(list[0].p.find(':') + 1),
          "three views in their order, one on the device, one with its hour (%zu)", list.size());
    CHECK(static_cast<int>(ed.session.cursor) == 2 && deviceViews("").size() == 1, "the device's view is no step of the patch (%d steps)", static_cast<int>(ed.session.cursor));
    // overwritten: the same id and place in the list, the camera's new place; written anew in the patch
    const std::string oldP = list[0].p;
    cam.setMode("orbit");
    cam.lookAt(200, 100, 200, 220, 150, 260);
    SavedView over = viewOfCamera(cam, "Crossing");
    over.id = a;
    CHECK(saveView(ed, over) == a, "overwritten under its id");
    list = allViews(ed);
    CHECK(list.size() == 3 && list[0].id == a && list[0].p != oldP && std::abs(list[0].pose.x - over.pose.x) < 0.01 && list[0].n == 1, "the view has the new place, its old place in the list");
    // the same again: no step
    const int steps = static_cast<int>(ed.session.cursor);
    saveView(ed, over);
    CHECK(static_cast<int>(ed.session.cursor) == steps, "saving the same again made a step");
    // order: the second one up; the first cannot go further up
    CHECK(moveView(ed, b, -1) && !moveView(ed, b, -1) && allViews(ed)[0].id == b && allViews(ed)[1].id == a, "one place up");
    CHECK(moveView(ed, c, -1) && allViews(ed)[1].id == c && moveView(ed, c, 1) && allViews(ed)[2].id == c, "the device's view moves among the patch's");
    // deleted, undone
    CHECK(removeView(ed, a) && allViews(ed).size() == 2 && !removeView(ed, "v-nosuch"), "deleted");
    CHECK(ed.undo() && allViews(ed).size() == 3, "undone: it is back");
    const std::optional<Finished> f = ed.finish("Views", false);
    int inPatch = 0;
    if (f)
      for (const patch::Op& o : f->doc->ops) inPatch += o.op == "content" && o.k == "view" ? 1 : 0;
    CHECK(f && inPatch >= 2 && readViews(*m.set).size() == 2, "the finished patch has its two views (%zu operations)", f ? f->doc->ops.size() : 0);
    if (f) kept = f->doc->id;
  }
  {
    TownMap again(&store);
    const std::vector<SavedView> list = readViews(*again.set);
    CHECK(list.size() == 2 && list[0].name == "From the roof" && list[1].name == "Crossing" && list[0].p.rfind(kept + ":", 0) == 0, "loaded again: %zu views of the patch", list.size());
    CHECK(again.set->count(patch::OpState::Applied) >= 2 && again.set->count(patch::OpState::Unsupported) == 0 && again.set->count(patch::OpState::Orphaned) == 0, "the applier knows a view: %s", again.set->reportText().c_str());
    Editor ed(again.host(&store));
    CHECK(allViews(ed).size() == 3, "with the device's: three");
  }
  forget();
}

void png() {
  const int W = 37, H = 21;
  std::vector<uint8_t> px(static_cast<size_t>(W * H * 4));
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      const size_t i = static_cast<size_t>(y * W + x) * 4;
      px[i] = static_cast<uint8_t>(x * 7);
      px[i + 1] = static_cast<uint8_t>(y * 11);
      px[i + 2] = static_cast<uint8_t>((x * y) & 255);
      px[i + 3] = 255;
    }
  const std::vector<uint8_t> file = encodePng(px.data(), W, H, true);
  int w = 0, h = 0;
  std::vector<uint8_t> rgb;
  CHECK(file.size() > 60 && file[1] == 'P' && pngSize(file, w, h) && w == W && h == H, "a PNG of %zu bytes, %d × %d", file.size(), w, h);
  CHECK(decodeOwnPng(file, w, h, rgb) && rgb.size() == static_cast<size_t>(W * H * 3), "read back");
  int wrong = 0;
  for (int y = 0; y < H && rgb.size() == static_cast<size_t>(W * H * 3); y++)
    for (int x = 0; x < W; x++) {
      // (the file's first row is the picture's top: the buffer's last)
      const size_t src = static_cast<size_t>((H - 1 - y) * W + x) * 4, dst = static_cast<size_t>(y * W + x) * 3;
      if (rgb[dst] != px[src] || rgb[dst + 1] != px[src + 1] || rgb[dst + 2] != px[src + 2]) wrong++;
    }
  CHECK(wrong == 0, "%d pixels are not what was written", wrong);
  // a flat picture packs to next to nothing
  std::vector<uint8_t> flat(640 * 360 * 4, 90);
  const std::vector<uint8_t> small = encodePng(flat.data(), 640, 360);
  CHECK(!small.empty() && small.size() < 4000, "a flat picture of 640 × 360 takes %zu bytes", small.size());
  CHECK(encodePng(nullptr, 4, 4).empty() && encodePng(px.data(), 0, 4).empty() && !pngSize({1, 2, 3}, w, h), "no picture of nothing");
}

std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

void screen() {
  forget();
  plat::native::savedFiles.clear();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  const El ui = dom::el("div"), canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const std::shared_ptr<Camera> camera = perspectiveCamera(60, 2, 0.1, 3000);
  std::unique_ptr<Shell> shell;
  std::unique_ptr<ViewsUi> panel;
  double hour = 9.25;
  int shots = 0;
  std::vector<std::string> said;
  ViewsHost vh;
  vh.editor = &ed;
  vh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  vh.redraw = [&] {
    if (shell) shell->refresh();
  };
  vh.camera = [&]() -> EditCamera* { return shell ? &shell->view : nullptr; };
  vh.hourNow = [&] { return hour; };
  vh.setHour = [&](double h) { hour = h; };
  vh.overlay = [&] { return ui; };
  vh.say = [&](const std::string& w) { said.push_back(w); };
  // (the game reads the drawing buffer back; here: a small picture whose first pixel says where the camera stood)
  vh.shoot = [&](const SavedView* view, std::function<void(Bytes)> done) {
    shots++;
    if (view) cameraToView(shell->view, *view);
    double e[3];
    shell->view.eye(e[0], e[1], e[2]);
    std::vector<uint8_t> px(8 * 8 * 4, static_cast<uint8_t>(static_cast<int>(std::abs(e[0])) & 255));
    done(encodePng(px.data(), 8, 8));
  };
  panel = std::make_unique<ViewsUi>(vh);
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [](double, double) { return 100.0; };
  host.more.push_back(ShellMore{"camera", "ed.c26.views.title", [&] { shell->openPanel("views"); }});
  host.panels["views"] = [&](const El& into) { panel->panel(into); };
  host.barExtra = [&] { return panel->barButton([&] { shell->openPanel(shell->openedPanel() == "views" ? "" : "views"); }, shell && shell->openedPanel() == "views"); };
  shell = std::make_unique<Shell>(host);
  shell->open(100, 100, 100);
  shell->frame(*camera);

  // the bar's camera opens the panel
  const El barBtn = shell->bar.querySelector(".ed-c26-views-btn");
  CHECK(barBtn && barBtn.getAttribute("aria-label") == "Views" && barBtn.querySelector("[data-icon=camera]"), "the bar has the camera button (%s)", barBtn ? barBtn.getAttribute("aria-label").c_str() : "none");
  if (barBtn) barBtn.click();
  CHECK(shell->openedPanel() == "views" && shell->panel.querySelector(".ed-c26-view-save"), "it opens the panel Views");
  CHECK(shell->panel.querySelectorAll(".ed-c26-cams [data-cam]").size() == 4 && shell->panel.querySelector(".ed-c26-cams [data-cam=orbit].on"), "the four cameras, the one in use marked");
  CHECK(!shell->panel.querySelector(".ed-c26-view") && shell->panel.querySelector(".ed-muted"), "no views yet");

  // the fly camera chosen: the editor's camera flies, the hint says how
  shell->panel.querySelector(".ed-c26-cams [data-cam=fly]").click();
  CHECK(shell->view.fly && shell->panel.querySelector(".ed-c26-cams [data-cam=fly].on") && !said.empty() && said.back().find("fly") != std::string::npos, "the fly camera (%s)", said.empty() ? "nothing said" : said.back().c_str());
  shell->panel.querySelector(".ed-c26-cams [data-cam=orbit]").click();
  CHECK(!shell->view.fly, "back to the orbit camera");

  // a name typed, the view saved: a card in the list
  El input = shell->panel.querySelector(".ed-c26-view-name");
  input.value("Market square");
  dom::native::dispatch(input, "input");
  shell->panel.querySelector(".ed-c26-view-save").click();
  std::vector<SavedView> list = allViews(ed);
  CHECK(list.size() == 1 && list[0].name == "Market square" && !list[0].device && list[0].hour < 0, "the view is saved in the patch (%zu)", list.size());
  El card = shell->panel.querySelector(".ed-c26-view");
  CHECK(card && wordsOf(card.querySelector(".ed-c26-view-title")) == "Market square" && wordsOf(card.querySelector(".ed-c26-view-where")) == "in the patch", "its card: %s", wordsOf(card).c_str());
  CHECK(!shell->panel.querySelector(".ed-c26-view-compare"), "nothing to compare before a picture");
  // a second one without a name, on the device, with the hour
  shell->view.pan(0.3, 0.2);
  shell->panel.querySelector(".ed-c26-flag[data-flag=device]").click();
  shell->panel.querySelector(".ed-c26-flag[data-flag=hour]").click();
  CHECK(shell->panel.querySelector(".ed-c26-flag[data-flag=device]").getAttribute("aria-checked") == "true", "the switch is on");
  shell->panel.querySelector(".ed-c26-view-save").click();
  list = allViews(ed);
  CHECK(list.size() == 2 && list[1].name == "View 2" && list[1].device && list[1].hour == 9.25, "the second: \"%s\", on the device, at %.2f", list.size() > 1 ? list[1].name.c_str() : "", list.size() > 1 ? list[1].hour : -1);
  CHECK(wordsOf(shell->panel.querySelectorAll(".ed-c26-view-where")[1]) == "on this device · 9:15", "where it is kept and its hour: %s", wordsOf(shell->panel.querySelectorAll(".ed-c26-view-where")[1]).c_str());

  // go there: the camera stands where the view was saved – and the world at its hour
  const std::string first = list[0].id, second = list[1].id;
  double e0[3], e1[3];
  hour = 12;
  shell->view.pan(0.5, 0.5);
  shell->panel.querySelector(".ed-c26-view[data-view=" + second + "] .ed-c26-view-go").click();
  eyeOf(shell->view, e0);
  CHECK(std::hypot(e0[0] - list[1].pose.x, e0[1] - list[1].pose.y, e0[2] - list[1].pose.z) < 0.02 && hour == 9.25, "the camera is at the view (%.2f m off), the hour %.2f", std::hypot(e0[0] - list[1].pose.x, e0[2] - list[1].pose.z), hour);

  // the picture of a view: the camera goes there, the file is named after it; "Compare" is offered then
  shell->view.pan(0.4, 0.1);
  shell->panel.querySelector(".ed-c26-view[data-view=" + first + "] .ed-c26-view-shot").click();
  eyeOf(shell->view, e1);
  CHECK(shots == 1 && plat::native::savedFiles.size() == 1 && plat::native::savedFiles[0].name == "view-Market-square.png" && plat::native::savedFiles[0].mime == "image/png", "the picture: %s",
        plat::native::savedFiles.empty() ? "none" : plat::native::savedFiles[0].name.c_str());
  int w = 0, h = 0;
  CHECK(!plat::native::savedFiles.empty() && pngSize(plat::native::savedFiles[0].bytes, w, h) && w == 8 && h == 8, "a PNG file");
  CHECK(std::hypot(e1[0] - list[0].pose.x, e1[2] - list[0].pose.z) < 0.02 && !panel->busy && panel->last.count(first) == 1, "taken from the view's place");
  // the same view again: the same picture
  shell->view.pan(-0.3, 0.6);
  panel->picture(first);
  CHECK(plat::native::savedFiles.size() == 2 && plat::native::savedFiles[1].bytes == plat::native::savedFiles[0].bytes, "the same view gives the same picture again");
  // compare: the last picture over the live one
  El cmp = shell->panel.querySelector(".ed-c26-view[data-view=" + first + "] .ed-c26-view-compare");
  CHECK(cmp, "Compare is offered once there is a picture");
  if (cmp) cmp.click();
  El blink = ui.querySelector("img.ed-c26-blink");
  CHECK(panel->comparing == first && blink && blink.getAttribute("src").rfind("data:image/png;base64,", 0) == 0, "the last picture lies over the live one");
  cmp = shell->panel.querySelector(".ed-c26-view[data-view=" + first + "] .ed-c26-view-compare");
  CHECK(cmp && cmp.getAttribute("aria-pressed") == "true", "its button is on");
  if (cmp) cmp.click();
  CHECK(panel->comparing.empty() && !ui.querySelector("img.ed-c26-blink"), "ended: the picture is gone");
  // all views' pictures, and of what is seen now
  shell->panel.querySelector(".ed-c26-shot-all").click();
  CHECK(plat::native::savedFiles.size() == 4 && plat::native::savedFiles[3].name == "view-View-2.png" && !said.empty() && said.back() == "Pictures saved: 2", "all views: %zu files, \"%s\"", plat::native::savedFiles.size(), said.back().c_str());
  shell->panel.querySelector(".ed-c26-shot").click();
  CHECK(plat::native::savedFiles.size() == 5 && plat::native::savedFiles[4].name == "view-now.png", "what is seen now: %s", plat::native::savedFiles.back().name.c_str());

  // order, overwrite, delete
  shell->panel.querySelector(".ed-c26-view[data-view=" + second + "] .ed-c26-view-up").click();
  CHECK(allViews(ed)[0].id == second && shell->panel.querySelector(".ed-c26-view").dataset("view") == second && shell->panel.querySelector(".ed-c26-view .ed-c26-view-up").disabled(), "one up: it is first, and cannot go further");
  shell->view.setMode("orbit");
  shell->view.lookAt(40, 100, 60, 60, 150, 100);
  shell->panel.querySelector(".ed-c26-view[data-view=" + first + "] .ed-c26-view-over").click();
  double e2[3];
  eyeOf(shell->view, e2);
  list = allViews(ed);
  CHECK(list.size() == 2 && list[1].id == first && list[1].name == "Market square" && std::hypot(list[1].pose.x - e2[0], list[1].pose.z - e2[2]) < 0.02, "overwritten with the camera's place");
  shell->panel.querySelector(".ed-c26-view[data-view=" + second + "] .ed-c26-view-delete").click();
  CHECK(allViews(ed).size() == 1 && shell->panel.querySelectorAll(".ed-c26-view").size() == 1 && !shell->panel.querySelector(".ed-c26-shot-all"), "deleted: one view, no \"all\"");
  // the panel More has the entry too
  shell->openPanel("");
  shell->moreBtn.click();
  bool found = false;
  for (const El& e : shell->panel.querySelectorAll(".ed-more-entry")) found = found || wordsOf(e) == "Views";
  CHECK(found, "the panel More has Views");
  shell->close();
  ui.remove();
  canvas.remove();
  forget();
}

}  // namespace

/** the drive-check camera's course: along the road the camera looks down, in the right-hand lane, on through the junctions */
void roads() {
  TownOptions o;
  o.cols = 3;
  o.rows = 3;
  o.block = 100;
  Town town = makeTown(o);
  World& w = *town.world;
  // on the street from (0, 0) to (100, 0), looking east (forward is (−sin yaw, −cos yaw))
  const double east = -M_PI / 2;
  const std::vector<ed::LaneRidePoint> c = ed::laneCourse(w, 50, 1, east);
  CHECK(c.size() > 50, "a course of %zu points", c.size());
  if (c.size() < 2) return;
  // (right of the way east is south, +z: half a lane of 2.75 m)
  CHECK(std::abs(c[0].x - 50) < 2.5 && std::abs(c[0].z - 1.375) < 0.3, "it begins in the right-hand lane: %.2f, %.2f", c[0].x, c[0].z);
  bool monotone = true, steps = true, limits = true;
  for (size_t i = 1; i < c.size(); i++) {
    monotone = monotone && c[i].m >= c[i - 1].m;
    steps = steps && std::hypot(c[i].x - c[i - 1].x, c[i].z - c[i - 1].z) < 12;
    limits = limits && std::abs(c[i].speed - 50 / 3.6) < 1e-6;
  }
  CHECK(monotone && steps && limits, "its metres grow, its points close, its speed the limit (50 km/h)");
  // straight on through (100, 0) to the corner (200, 0), round it to the south – and never the same street twice
  double eastMost = 0, southMost = 0;
  for (const ed::LaneRidePoint& p : c) {
    eastMost = std::max(eastMost, p.x);
    southMost = std::max(southMost, p.z);
  }
  CHECK(eastMost > 195 && southMost > 195 && c.back().m > 500 && c.back().m < 1500, "on through the junctions: east to %.0f, south to %.0f, %.0f m", eastMost, southMost, c.back().m);
  double x = 0, y = 0, z = 0, yaw = 0, speed = 0;
  CHECK(ed::laneCourseAt(c, 10, x, y, z, yaw, speed) && std::abs(x - 60) < 2.6 && std::abs(yaw - east) < 0.05 && std::abs(y - 100) < 0.5 && speed > 13, "after 10 m: %.1f, %.1f looking %.2f", x, z, yaw);
  CHECK(!ed::laneCourseAt(c, c.back().m + 1, x, y, z, yaw, speed), "beyond its end: nothing");
  // looking west: the other way, in the other lane
  const std::vector<ed::LaneRidePoint> back = ed::laneCourse(w, 50, 1, -east);
  CHECK(back.size() > 10 && back[5].x < back[0].x && std::abs(back[0].z + 1.375) < 0.3, "looking west: westwards, north of the middle (%.2f)", back.empty() ? 0.0 : back[0].z);
  CHECK(ed::laneCourse(w, 50, -60, east).empty(), "no road within 40 m: no course");
}

int main() {
  roads();
  cameras();
  views();
  png();
  screen();
  if (failures) {
    std::printf("editor_views_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_views_test: ok\n");
  return 0;
}
