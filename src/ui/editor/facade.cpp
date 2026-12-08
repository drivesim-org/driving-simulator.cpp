// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/facade.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/facade.h"
#include "platform/plat.h"
#include "ui/editor/icons.h"
#include "ui/editor/library.h"
#include "ui/editor/shell.h"

namespace fs::ed {

namespace {

using dom::el;

/** the wall view's least scale (px a metre: a storey of 2.9 m about 52 px, a column of windows about as wide) and how
 *  much bigger ± makes it */
constexpr double WALL_PX = 18;
constexpr double WALL_ZOOM_MAX = 3.4;

std::string wallMetres(double v) { return toFixed(v, std::abs(v - std::round(v)) < 1e-6 ? 0 : 1) + " m"; }

/** a percentage for CSS */
std::string pct(double v) { return toFixed(std::clamp(v, -50.0, 150.0), 3) + "%"; }

dom::El wallStep(Shell& shell, const std::string& label, const std::string& value, const char* act, std::function<void(int)> by) {
  const dom::El row = el("div", "ed-line");
  row.dataset("act", act);
  const dom::El ctl = el("div", "ed-ctl");
  ctl.append(shell.makeButton("ed-step", "−", "", [by] { by(-1); }), el("output", "", value), shell.makeButton("ed-step", "+", "", [by] { by(1); }));
  row.append(el("label", "", label), ctl);
  return row;
}

/** a rectangle of the wall (u0, v0, u1, v1 in metres) as a box of the drawing */
dom::El piece(const char* cls, double u0, double v0, double u1, double v1, double L, double top) {
  const dom::El d = el("div", cls);
  d.style("left", pct(u0 / L * 100));
  d.style("width", pct((u1 - u0) / L * 100));
  d.style("bottom", pct(v0 / top * 100));
  d.style("height", pct((v1 - v0) / top * 100));
  return d;
}

}  // namespace

void drawWallView(Shell& shell, const dom::El& box) {
  Editor& ed = *shell.editor();
  ThingsUi& things = *shell.things;
  const std::optional<WallView> first = wallView(ed, 0);
  if (!first) return;
  if (things.wall < 0 || static_cast<size_t>(things.wall) >= first->walls) things.wall = 0;
  const size_t wall = static_cast<size_t>(things.wall);
  const std::optional<WallView> view = wall == 0 ? first : wallView(ed, wall);
  if (!view) return;
  const WallView& v = *view;
  box.append(el("h4", "", shell.phrase("ed.bldg.wallView")));
  // which wall: the arrows, or a tap on the building
  {
    const dom::El row = el("div", "ed-actions ed-wall-pick");
    row.dataset("act", "wallPick");
    const size_t n = v.walls;
    const dom::El prev = iconButton("ed-step", "left", "", shell.phrase("ed.wall.prev"), [&shell, n] {
      shell.things->wall = static_cast<long>((static_cast<size_t>(shell.things->wall) + n - 1) % n);
      shell.refresh();
    });
    prev.dataset("act", "wallPrev");
    const dom::El next = iconButton("ed-step", "right", "", shell.phrase("ed.wall.next"), [&shell, n] {
      shell.things->wall = static_cast<long>((static_cast<size_t>(shell.things->wall) + 1) % n);
      shell.refresh();
    });
    next.dataset("act", "wallNext");
    const dom::El which = el("output", "ed-wall-which", shell.phrase("ed.wall.which", {{"n", std::to_string(wall + 1)}, {"count", std::to_string(n)}}) + " · " + wallMetres(v.length));
    const bool picking = things.tool == "wall";
    const dom::El pick = iconButton(std::string("ed-wide") + (picking ? " on" : ""), "goto", shell.phrase("ed.wall.pick"), "", [&shell, picking] {
      shell.moving = false;
      shell.things->arm(picking ? "" : "wall");
      shell.refresh();
    });
    pick.dataset("act", "wallTap");
    row.append(prev, which, next, pick);
    box.append(row);
  }
  // the drawing: the wall in metres, its gable above the eaves, its storeys, what is on it
  double roofTop = 0;
  for (const auto& t : v.top) roofTop = std::max(roofTop, t[1]);
  const double L = std::max(0.5, v.length), H = v.height, top = H + roofTop + 0.3;
  // (v24-fix3: never smaller than WALL_PX a metre – a storey or a column of windows a finger's width; a long wall
  //  is wider than the sheet and scrolls sideways in its frame, a high one upwards; ± makes it bigger still)
  things.wallZoom = std::clamp(things.wallZoom, 1.0, WALL_ZOOM_MAX);
  if (things.wallScrollOf != static_cast<long>(wall)) {
    things.wallScrollOf = static_cast<long>(wall);
    things.wallScroll = 0;
    things.wallScrollY = -1;
  }
  const double least = L * WALL_PX * things.wallZoom;
  const dom::El frameBox = el("div", "ed-wallscroll");
  frameBox.dataset("act", "wallScroll");
  const dom::El draw = el("div", "ed-wallview");
  draw.dataset("wall", std::to_string(wall));
  draw.style("aspect-ratio", toFixed(L, 2) + " / " + toFixed(top, 2));
  // (a short wall as before: the sheet's width at most, not higher than about 220 px – but not below the least scale)
  draw.style("width", "max(" + toFixed(least, 0) + "px, min(100%, " + toFixed(std::max(120.0, 220 * L / top), 0) + "px))");
  draw.style("min-width", toFixed(least, 0) + "px");
  {
    const dom::El body = piece("ed-wv-wall", 0, 0, L, H, L, top);
    body.style("background", v.colour);
    draw.append(body);
    if (roofTop > 0.05) {
      // (the gable: the part above the eaves, cut to the roof's line)
      const dom::El gable = piece("ed-wv-wall ed-wv-gable", 0, H, L, H + roofTop, L, top);
      gable.style("background", v.colour);
      std::string poly = "polygon(0% 100%";
      for (const auto& t : v.top) poly += ", " + pct(t[0] / L * 100) + " " + pct(100 - t[1] / roofTop * 100);
      poly += ", 100% 100%)";
      gable.style("clip-path", poly);
      draw.append(gable);
    }
    for (int k = 1; k < v.layout.storeys; k++) {
      const double y = k * 2.9;
      if (y < H) draw.append(piece("ed-wv-floor", 0, y, L, y, L, top));
    }
    const gen::ObservedWall& w = v.layout.w;
    for (const auto& s : w.shopfront) draw.append(piece("ed-wv-shop", s[0], s[1], s[2], s[3], L, top));
    for (size_t i = 0; i < w.windows.size(); i++) {
      const auto& r = w.windows[i];
      const bool own = i < v.layout.winFrom.size() && !v.layout.winFrom[i].empty();
      draw.append(piece(own ? "ed-wv-win ed-wv-own" : "ed-wv-win", r[0], r[1], r[2], r[3], L, top));
    }
    for (const auto& b : w.balconies) draw.append(piece("ed-wv-balc", b[0], b[2], b[1], b[2] + 1.0, L, top));
    for (size_t i = 0; i < w.doors.size(); i++) {
      const auto& d = w.doors[i];
      draw.append(piece("ed-wv-door", d[0], d[1], d[2], d[3], L, top));
      // (its steps: a block under it)
      if (i < v.layout.steps.size() && v.layout.steps[i] > 0) draw.append(piece("ed-wv-steps", d[0] - 0.25, 0, d[2] + 0.25, d[1], L, top));
    }
  }
  // a tap on the drawing: what the brush says, at that place of the wall
  draw.on("click", [&shell, wall, L, top](dom::Event& e) {
    const dom::El target = e.currentTarget();
    if (!target) return;
    const dom::Rect r = target.getBoundingClientRect();
    if (r.width <= 0 || r.height <= 0) return;
    const double u = (e.clientX - r.left) / r.width * L, vv = (r.bottom() - e.clientY) / r.height * top;
    Editor& editor = *shell.editor();
    const std::string brush = shell.things->wallBrush;
    if (!tapWall(editor, wall, brush, u, vv)) {
      shell.refresh();
      shell.say(shell.phrase(brush == "erase" ? "ed.wall.byRule" : "ed.wall.noFit"));
    }
  });
  frameBox.append(draw);
  box.append(frameBox);
  {
    // (where it was scrolled to: again after the redraw – once the page has laid it out; at first a high drawing shows
    //  its foot – the storeys and their windows – not the gable's top)
    ThingsUi* ui = shell.things.get();
    frameBox.on("scroll", [ui, frameBox] {
      ui->wallScroll = frameBox.num("scrollLeft");
      ui->wallScrollY = frameBox.num("scrollTop");
    });
    const double at = things.wallScroll, atY = things.wallScrollY;
    const auto place = [frameBox, at, atY] {
      frameBox.set("scrollLeft", at);
      frameBox.set("scrollTop", atY < 0 ? frameBox.num("scrollHeight") : atY);
    };
    place();
    plat::setTimeout([frameBox, place] {
      if (frameBox.isConnected()) place();
    }, 0);
  }
  // the drawing's size
  {
    const dom::El zoom = wallStep(shell, shell.phrase("ed.wall.zoom"), toFixed(std::round(things.wallZoom * 100), 0) + " %", "wallZoom", [&shell](int by) {
      ThingsUi& ui = *shell.things;
      const double was = ui.wallZoom;
      ui.wallZoom = std::clamp(std::round(was * (by > 0 ? 1.5 : 1 / 1.5) * 100) / 100, 1.0, WALL_ZOOM_MAX);
      // (what was in the middle of the frame stays about there)
      ui.wallScroll *= ui.wallZoom / was;
      if (ui.wallScrollY > 0) ui.wallScrollY *= ui.wallZoom / was;
      shell.refresh();
    });
    box.append(zoom);
  }
  if (v.party) {
    box.append(el("small", "ed-muted", shell.phrase("ed.wall.party")));
    return;
  }
  // what a tap puts
  {
    const dom::El brushes = el("div", "ed-choices");
    brushes.dataset("act", "wallBrush");
    for (const auto& [b, key] : {std::pair<const char*, const char*>{"window", "ed.wall.window"}, {"door", "ed.bldg.door"}, {"balcony", "ed.bldg.balcony"}, {"shop", "ed.bldg.shop"}, {"erase", "ed.wall.erase"}}) {
      const std::string which = b;
      const dom::El btn = iconButton(std::string("ed-choice") + (things.wallBrush == which ? " on" : ""), which == "erase" ? "delete" : "", shell.phrase(key), "", [&shell, which] {
        shell.things->wallBrush = which;
        shell.refresh();
      });
      btn.dataset("brush", which);
      brushes.append(btn);
    }
    box.append(brushes);
    box.append(el("small", "ed-muted", shell.phrase("ed.wall.tapHint")));
  }
  // the windows by rule on this wall: columns, storeys, size
  const WallFacade& f = v.facade;
  box.append(wallStep(shell, shell.phrase("ed.wall.cols"), f.cols < 0 ? shell.phrase("ed.wall.colsAuto") : std::to_string(f.cols), "wallCols", [&ed, wall, f](int by) {
    // (from "as many as fit" down: one fewer than there are now)
    int now = f.cols;
    if (now < 0) {
      const std::optional<WallView> w = wallView(ed, wall);
      // (the columns there are now: the places along the wall of the windows by rule)
      std::vector<double> at;
      if (w)
        for (size_t i = 0; i < w->layout.winFrom.size() && i < w->layout.w.windows.size(); i++)
          if (w->layout.winFrom[i].empty() && std::none_of(at.begin(), at.end(), [&](double a) { return std::abs(a - w->layout.w.windows[i][0]) < 0.01; })) at.push_back(w->layout.w.windows[i][0]);
      now = static_cast<int>(at.size());
      if (by > 0) return;
    }
    setWallColumns(ed, wall, std::max(0, now + by));
  }));
  const int last = f.to < 0 ? v.layout.storeys - 1 : f.to;
  box.append(wallStep(shell, shell.phrase("ed.wall.first"), std::to_string(f.from), "wallFirst", [&ed, wall, f, last](int by) { setWallRows(ed, wall, std::clamp(f.from + by, 0, last), f.to); }));
  const int storeys = v.layout.storeys;
  box.append(wallStep(shell, shell.phrase("ed.wall.last"), f.to < 0 ? shell.phrase("ed.wall.top") : std::to_string(f.to), "wallLast", [&ed, wall, f, last, storeys](int by) {
    const int to = last + by;
    setWallRows(ed, wall, f.from, to >= storeys - 1 ? -1 : std::max(f.from, to));
  }));
  const std::array<double, 4> win = v.win;
  const auto size = [&ed, wall, win](size_t i, double step) {
    return [&ed, wall, win, i, step](int by) {
      std::array<double, 4> q = win;
      q[i] = std::round((q[i] + step * by) * 100) / 100;
      setWallWindows(ed, wall, q);
    };
  };
  box.append(wallStep(shell, shell.phrase("ed.bldg.winWidth"), wallMetres(win[0]), "wallWinWidth", size(0, 0.1)));
  box.append(wallStep(shell, shell.phrase("ed.bldg.winHeight"), wallMetres(win[1]), "wallWinHeight", size(1, 0.1)));
  box.append(wallStep(shell, shell.phrase("ed.bldg.winSill"), wallMetres(win[2]), "wallWinSill", size(2, 0.1)));
  // the steps up to its doors
  int steps = 0;
  for (size_t i = 0; i < v.layout.steps.size(); i++)
    if (i < v.layout.doorFrom.size() && v.layout.doorFrom[i] != "balc") steps = std::max(steps, v.layout.steps[i]);
  if (!f.doors.empty() || steps > 0) box.append(wallStep(shell, shell.phrase("ed.bldg.steps"), std::to_string(steps), "wallSteps", [&ed, wall, steps](int by) { setWallSteps(ed, wall, steps + by); }));
  const dom::El reset = iconButton("ed-wide", "undo", shell.phrase("ed.wall.clear"), "", [&ed, wall] { clearWall(ed, wall); });
  reset.dataset("act", "wallClear");
  box.append(reset);
}

}  // namespace fs::ed
