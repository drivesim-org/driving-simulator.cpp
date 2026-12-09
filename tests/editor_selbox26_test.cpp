// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What is selected in three dimensions (2.6.0, lane x – F3's leftover "a 3D outline of the selection";
 * ui/editor/selbox.h), on the small map of editor_things.h:
 *
 *  - the box of a lamp (a round thing, 5 m high), of a tree (as high as the tree), of a parked car (its model's
 *    length, width and height, turned as it stands), of a collision shape (from its foot above the ground to its
 *    top); a road and the ground have none;
 *  - through a camera: the path's corners are where the camera sees the box's – the top above the foot on the
 *    page; nothing when the box is behind the camera;
 *  - the shell draws it over the picture while the thing is selected (a `path.sel3d` in the outlines' layer), anew
 *    when another thing is selected or the thing was changed, and not when nothing is selected.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/collision.h"
#include "editor_things.h"
#include "engine/engine.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/editor/cards.h"
#include "ui/editor/selbox.h"
#include "ui/editor/shell.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

/** the numbers of a path's `d`, in their order */
std::vector<double> numbers(const std::string& d) {
  std::vector<double> out;
  std::string run;
  for (const char c : d + " ") {
    if ((c >= '0' && c <= '9') || c == '.' || c == '-') {
      run += c;
    } else if (!run.empty()) {
      out.push_back(std::atof(run.c_str()));
      run.clear();
    }
  }
  return out;
}

void boxes() {
  std::printf("  the box of a thing\n");
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  CHECK(ed.tap(above(140, 100.2), DOWN) && ed.selected->kind == "object", "the lamp");
  std::optional<SelBox> b = selectionBox(ed, *ed.selected);
  CHECK(b && b->xz.size() == 24 && b->y0 == 50 && b->y1 == 55, "a lamp: round, from the ground 5 m up (%zu corners, %g … %g)", b ? b->xz.size() / 2 : 0, b ? b->y0 : 0, b ? b->y1 : 0);
  if (b) {
    double r = 0;
    for (size_t i = 0; i + 1 < b->xz.size(); i += 2) r = std::max(r, std::hypot(b->xz[i] - 140, b->xz[i + 1] - 100));
    CHECK(r > 0.1 && r < 1, "round the lamp (%g m)", r);
  }
  CHECK(ed.tap(above(220.3, 100), DOWN) && ed.selected->kind == "tree", "the second tree");
  b = selectionBox(ed, *ed.selected);
  CHECK(b && b->y1 - b->y0 == 8 && b->xz.size() == 24, "a tree: as high as it is (%g m)", b ? b->y1 - b->y0 : 0);
  CHECK(ed.tap(above(200, 305), DOWN) && ed.selected->kind == "parked", "a parked car: %s", ed.selected ? ed.selected->kind.c_str() : "-");
  b = selectionBox(ed, *ed.selected);
  if (b && b->xz.size() == 8) {
    // (it stands along the street: its long side east–west)
    double x0 = 1e9, x1 = -1e9, z0 = 1e9, z1 = -1e9;
    for (size_t i = 0; i < 8; i += 2) {
      x0 = std::min(x0, b->xz[i]);
      x1 = std::max(x1, b->xz[i]);
      z0 = std::min(z0, b->xz[i + 1]);
      z1 = std::max(z1, b->xz[i + 1]);
    }
    CHECK(x1 - x0 > 3.2 && x1 - x0 < 6 && z1 - z0 > 1.4 && z1 - z0 < 2.4 && b->y1 - b->y0 > 1.1 && b->y1 - b->y0 < 2.6, "a car's box: %g × %g × %g m", x1 - x0, z1 - z0, b->y1 - b->y0);
    CHECK(std::abs((x0 + x1) / 2 - 200) < 0.1 && std::abs((z0 + z1) / 2 - 305) < 0.1, "round the car");
  } else {
    CHECK(false, "a car's box has four corners");
  }
  CHECK(ed.tap(above(200, 300.5), DOWN) && ed.selected->kind == "edge" && !selectionBox(ed, *ed.selected), "a road has none");
  CHECK(ed.tap(above(400, 400), DOWN) && ed.selected->kind == "ground" && !selectionBox(ed, *ed.selected), "the ground has none");
  // a collision shape with its foot above the ground
  patch::CollShape s;
  s.x = 170;
  s.z = 120;
  s.y = JS_NAN;
  s.w = 2;
  s.l = 3;
  s.h = 1.5;
  s.up = 2;
  CHECK(addShape(ed, s) && ed.selected && ed.selected->kind == "collider", "a beam: a box whose foot is 2 m up");
  b = selectionBox(ed, *ed.selected);
  CHECK(b && b->xz.size() == 8 && std::abs(b->y0 - 52) < 0.01 && std::abs(b->y1 - 53.5) < 0.01, "from its foot to its top (%g … %g)", b ? b->y0 : 0, b ? b->y1 : 0);
}

void seen() {
  std::printf("  through the camera\n");
  SelBox b;
  b.xz = {99, 99, 101, 99, 101, 101, 99, 101};
  b.y0 = 50;
  b.y1 = 56;
  const auto camera = perspectiveCamera(60, 2, 0.1, 3000);
  camera->position.set(100, 53, 130);
  camera->lookAt(100, 53, 100);
  camera->updateProjectionMatrix();
  camera->updateMatrixWorld(true);
  const dom::Rect page{0, 0, 800, 400};
  const std::string d = selectionPath(b, *camera, page, page);
  const std::vector<double> n = numbers(d);
  // the foot (4 corners), the top (4), four uprights (2 each): 16 places
  CHECK(n.size() == 32, "the foot, the top and four uprights (%zu numbers): %s", n.size(), d.c_str());
  if (n.size() == 32) {
    double footY = 0, topY = 0, minX = 1e9, maxX = -1e9;
    for (size_t i = 0; i < 4; i++) {
      footY += n[i * 2 + 1] / 4;
      topY += n[8 + i * 2 + 1] / 4;
      minX = std::min(minX, n[i * 2]);
      maxX = std::max(maxX, n[i * 2]);
    }
    CHECK(topY < footY - 40, "the top is above the foot on the page (%g / %g)", topY, footY);
    CHECK(minX > 300 && maxX < 500 && minX < 400 && maxX > 400, "round the middle of the picture (%g … %g)", minX, maxX);
    CHECK(std::abs((footY + topY) / 2 - 200) < 12, "at the camera's height: the middle of the picture (%g)", (footY + topY) / 2);
  }
  camera->lookAt(100, 53, 160);
  camera->updateMatrixWorld(true);
  CHECK(selectionPath(b, *camera, page, page).empty(), "behind the camera: nothing");
  SelBox none;
  CHECK(selectionPath(none, *camera, page, page).empty(), "no box: nothing");
}

void screen() {
  std::printf("  the shell draws it\n");
  forgetDevice();
  Cards::off = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const El ui = dom::el("div");
  const El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const auto camera = perspectiveCamera(60, 2, 0.1, 3000);
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [&p](double x, double z) { return p.tiles->heightAt(x, z); };
  host.leave = [](const std::string&) {};
  Shell shell(host);
  shell.open(140, 50, 100);
  shell.frame(*camera);
  const auto drawn = [&] { return shell.outlineLayer.get("innerHTML"); };
  CHECK(drawn().find("sel3d") == std::string::npos, "nothing selected: no box");
  ed.tap(above(140, 100.2), DOWN);
  shell.frame(*camera);
  const std::string lamp = drawn();
  CHECK(lamp.find("<path class='sel3d'") != std::string::npos, "the lamp selected: its box is drawn (%s)", lamp.substr(0, 120).c_str());
  CHECK(shell.selBox && shell.selBox->y1 - shell.selBox->y0 == 5, "5 m high");
  // (the ring at its foot stays)
  CHECK(!shell.mark.hidden(), "the mark at its foot stays");
  ed.tap(above(220.3, 100), DOWN);
  shell.frame(*camera);
  CHECK(shell.selBox && shell.selBox->y1 - shell.selBox->y0 == 8 && drawn() != lamp, "the tree selected: another box (8 m high)");
  // the tree made taller: its box with it
  ed.set("h", Json(14));
  shell.frame(*camera);
  CHECK(shell.selBox && shell.selBox->y1 - shell.selBox->y0 == 14, "taller: the box follows (%g)", shell.selBox ? shell.selBox->y1 - shell.selBox->y0 : 0);
  ed.select(std::nullopt);
  shell.frame(*camera);
  CHECK(!shell.selBox && drawn().find("sel3d") == std::string::npos, "nothing selected again: gone");
  shell.close();
  Cards::off = false;
  forgetDevice();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  boxes();
  seen();
  screen();
  if (failures) {
    std::printf("editor_selbox26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_selbox26_test: ok\n");
  return 0;
}
