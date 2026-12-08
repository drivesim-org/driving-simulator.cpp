// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/building.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/building.h"
#include "editor/tools/building_roof.h"
#include "ui/editor/facade.h"
#include "ui/editor/icons.h"
#include "ui/editor/library.h"
#include "ui/editor/shell.h"
#include "world/tilefmt.h"
#include "worldgen/buildings.h"

namespace fs::ed {

namespace {

using dom::el;

std::string metres(double v) { return toFixed(v, v == std::round(v) ? 0 : std::abs(v * 10 - std::round(v * 10)) < 1e-6 ? 1 : 2) + " m"; }

dom::El stepRow(Shell& shell, const std::string& label, const std::string& value, const char* act, std::function<void(int)> by) {
  const dom::El row = el("div", "ed-line");
  row.dataset("act", act);
  const dom::El ctl = el("div", "ed-ctl");
  ctl.append(shell.makeButton("ed-step", "−", "", [by] { by(-1); }), el("output", "", value), shell.makeButton("ed-step", "+", "", [by] { by(1); }));
  row.append(el("label", "", label), ctl);
  return row;
}

}  // namespace

void drawBuildingInspector(Shell& shell, const dom::El& inspector) {
  Editor& ed = *shell.editor();
  const std::optional<BuildingSpec> now = buildingNow(ed);
  if (!now) return;
  const dom::El box = el("div", "ed-building");
  // where it stands: moved by a drag, turned, a corner pulled
  const dom::El acts = el("div", "ed-actions");
  const dom::El move = iconButton(std::string("ed-wide") + (shell.moving ? " on" : ""), "move", shell.phrase("ed.move"), "", [&shell] {
    shell.moving = !shell.moving;
    shell.refresh();
  });
  move.dataset("act", "moveBuilding");
  const bool cornering = shell.things && shell.things->tool == "corner";
  const dom::El corner = iconButton(std::string("ed-wide") + (cornering ? " on" : ""), "corner", shell.phrase("ed.bldg.corner"), "", [&shell, cornering] {
    shell.moving = false;
    shell.things->arm(cornering ? "" : "corner");
    shell.refresh();
  });
  corner.dataset("act", "corner");
  acts.append(move, corner);
  box.append(acts);
  box.append(stepRow(shell, shell.phrase("ed.bldg.turn"), "15°", "turn", [&ed](int by) { turnBuilding(ed, 15.0 * by); }));
  // its size: along its long side and across it, half a metre a step
  box.append(stepRow(shell, shell.phrase("ed.bldg.length"), "0.5 m", "length", [&ed](int by) { resizeBuilding(ed, false, 0.5 * by); }));
  box.append(stepRow(shell, shell.phrase("ed.bldg.width"), "0.5 m", "width", [&ed](int by) { resizeBuilding(ed, true, 0.5 * by); }));
  // its height: storeys (as the map's build counts them), or half a metre
  const int storeys = storeysOf(now->h);
  box.append(stepRow(shell, shell.phrase("ed.bldg.storeys"), std::to_string(storeys), "storeys", [&ed, &shell, storeys](int by) {
    Json m = Json::makeObject();
    m.set("h", Json(storeysHeight(std::max(1, storeys + by))));
    changeBuilding(ed, m, "ed.step.height");
    shell.refresh();
  }));
  const double h = now->h;
  box.append(stepRow(shell, shell.phrase("ed.bldg.height"), metres(std::round(h * 10) / 10), "height", [&ed, h](int by) {
    Json m = Json::makeObject();
    m.set("h", Json(std::max(2.0, std::round((h + 0.5 * by) * 10) / 10)));
    changeBuilding(ed, m, "ed.step.height");
  }));
  box.append(el("small", "ed-muted", shell.phrase("ed.bldg.windows")));
  // --- the roof: its form, the ridge's height and way, what covers it and its colour ---
  box.append(el("h4", "", shell.phrase("ed.bldg.roof")));
  {
    const dom::El forms = el("div", "ed-choices");
    forms.dataset("act", "roofForm");
    // (2.4.0: beside the map's flat, gable and hipped roofs half-hipped, pent, mansard and pyramid roofs – building_roof.h)
    for (const std::string& form : roofForms()) {
      const bool is = now->roof == form;
      const bool fits = roofFits(now->p, form);
      const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : "") + (fits ? "" : " ed-off"), "", shell.phrase("ed.roof." + form), "", [&ed, &shell, form] {
        if (!setRoofForm(ed, form)) shell.say(shell.phrase(form == "pyramid" ? "ed.bldg.pyramidNot" : "ed.bldg.roofRect"));
      });
      b.dataset("form", form);
      forms.append(b);
    }
    box.append(forms);
    if (!canPitch(*now)) box.append(el("small", "ed-muted", shell.phrase("ed.bldg.roofRect")));
  }
  if (now->roof != "flat") {
    // the roof's height above the eaves (no higher than its form allows), the way its ridge runs
    const double r = now->r;
    const double most = roofLimit(now->p, now->roof, now->dir >= 0 ? now->dir % 2 : -1);
    box.append(stepRow(shell, shell.phrase("ed.bldg.ridge"), metres(std::round(std::min(r, most) * 10) / 10), "ridge", [&ed, r, most](int by) {
      Json m = Json::makeObject();
      m.set("r", Json(std::clamp(std::round((std::min(r, most) + 0.5 * by) * 10) / 10, 0.5, std::max(0.5, most))));
      changeBuilding(ed, m, "ed.step.roof");
    }));
  }
  if (ridgeAxisOf(*now) >= 0) {
    const dom::El turn = iconButton("ed-wide", "rotate", shell.phrase("ed.bldg.ridgeTurn"), "", [&ed] { turnRidge(ed); });
    turn.dataset("act", "ridgeTurn");
    box.append(turn);
  }
  {
    // the eaves out over the walls (a quarter of a metre a step)
    const double ov = now->ov;
    box.append(stepRow(shell, shell.phrase("ed.bldg.overhang"), metres(ov), "overhang", [&ed, ov](int by) { setOverhang(ed, ov + 0.25 * by); }));
  }
  const auto swatches = [&](const char* act, const std::vector<gen::RGB>& colours, const std::string& current, const char* member) {
    const dom::El set = el("div", "ed-choices");
    set.dataset("act", act);
    for (const gen::RGB& c : colours) {
      char css[16];
      std::snprintf(css, sizeof css, "#%02x%02x%02x", c[0], c[1], c[2]);
      const std::string hex = css;
      const dom::El b = iconButton(std::string("ed-choice ed-swatch") + (hex == current ? " on" : ""), "", "", hex, [&ed, hex, member] {
        Json m = Json::makeObject();
        m.set(member, Json(hex));
        changeBuilding(ed, m, "ed.step.look");
      });
      b.style("background", hex);
      set.append(b);
    }
    return set;
  };
  {
    // what covers it: tiles, a flat roof's (bitumen, gravel), metal
    const int rs = now->rs >= 0 ? now->rs : now->roof == "flat" ? BS_ROOF_FLAT : BS_ROOF_TILES;
    const dom::El covers = el("div", "ed-choices");
    covers.dataset("act", "roofStyle");
    for (const auto& [style, key] : {std::pair{BS_ROOF_TILES, "ed.roofStyle.tiles"}, std::pair{BS_ROOF_FLAT, "ed.roofStyle.flat"}, std::pair{BS_ROOF_METAL, "ed.roofStyle.metal"}}) {
      const int st = style;
      covers.append(iconButton(std::string("ed-choice") + (rs == st ? " on" : ""), "", shell.phrase(key), "", [&ed, st] {
        Json m = Json::makeObject();
        m.set("rs", Json(st));
        changeBuilding(ed, m, "ed.step.look");
      }));
    }
    box.append(el("label", "", shell.phrase("ed.bldg.roofStyle")), covers);
    std::vector<gen::RGB> colours = gen::palette(rs == BS_ROOF_METAL ? "metal" : rs == BS_ROOF_FLAT ? "flat" : "tile");
    if (rs == BS_ROOF_FLAT)
      for (const gen::RGB& c : gen::palette("low")) colours.push_back(c);
    box.append(el("label", "", shell.phrase("ed.bldg.roofColour")), swatches("roofColour", colours, now->rc, "rc"));
  }
  // --- the walls: what they are and their colour ---
  box.append(el("h4", "", shell.phrase("ed.bldg.walls")));
  {
    const dom::El kinds = el("div", "ed-choices");
    kinds.dataset("act", "wallStyle");
    for (const auto& [style, key] : {std::pair{BS_WALL_HOUSE, "ed.wallStyle.house"}, std::pair{BS_WALL_BRICK, "ed.wallStyle.brick"}, std::pair{BS_WALL_COMMERCIAL, "ed.wallStyle.commercial"},
                                     std::pair{BS_WALL_PUBLIC, "ed.wallStyle.public"}, std::pair{BS_WALL_CHURCH, "ed.wallStyle.church"}, std::pair{BS_WALL_GARAGE, "ed.wallStyle.garage"},
                                     std::pair{BS_WALL_PLAIN, "ed.wallStyle.plain"}}) {
      const int st = style;
      kinds.append(iconButton(std::string("ed-choice") + (now->st == st ? " on" : ""), "", shell.phrase(key), "", [&ed, st] {
        Json m = Json::makeObject();
        m.set("st", Json(st));
        changeBuilding(ed, m, "ed.step.look");
      }));
    }
    box.append(kinds);
    const int st = now->st;
    const char* pal = st == BS_WALL_HOUSE || st == BS_WALL_BRICK ? "house" : st == BS_WALL_COMMERCIAL ? "commercial" : st == BS_WALL_PUBLIC || st == BS_WALL_CHURCH ? "public" : "garage";
    std::vector<gen::RGB> colours = gen::palette(pal);
    // (facing brick: the reds and browns of brick)
    if (st == BS_WALL_BRICK) colours = {{180, 88, 62}, {160, 82, 58}, {142, 74, 56}, {196, 112, 78}, {120, 70, 56}, {170, 120, 90}};
    box.append(el("label", "", shell.phrase("ed.bldg.wallColour")), swatches("wallColour", colours, now->wc, "wc"));
  }
  // --- the facade: windows laid out here, a door with steps, balconies ---
  box.append(el("h4", "", shell.phrase("ed.bldg.facade")));
  {
    const dom::El mode = el("div", "ed-choices");
    mode.dataset("act", "windows");
    mode.append(iconButton(std::string("ed-choice") + (!now->win ? " on" : ""), "", shell.phrase("ed.bldg.winAuto"), "", [&ed] {
                  Json m = Json::makeObject();
                  m.set("win", Json());
                  changeBuilding(ed, m, "ed.step.facade");
                }),
                iconButton(std::string("ed-choice") + (now->win ? " on" : ""), "", shell.phrase("ed.bldg.winRule"), "", [&ed] {
                  Json m = Json::makeObject();
                  Json a = Json::makeArray();
                  for (const double v : defaultWindows()) a.push(Json(v));
                  m.set("win", std::move(a));
                  changeBuilding(ed, m, "ed.step.facade");
                }));
    box.append(mode);
  }
  // (one number of a member of four, a step at a time)
  const auto part = [&](const char* member, const std::optional<std::array<double, 4>>& have, size_t i, double step, double lo) {
    return [&ed, member, have, i, step, lo](int by) {
      if (!have) return;
      std::array<double, 4> q = *have;
      q[i] = std::max(lo, std::round((q[i] + step * by) * 100) / 100);
      Json m = Json::makeObject();
      Json a = Json::makeArray();
      for (const double v : q) a.push(Json(v));
      m.set(member, std::move(a));
      changeBuilding(ed, m, "ed.step.facade");
    };
  };
  if (now->win) {
    const auto& w = *now->win;
    box.append(stepRow(shell, shell.phrase("ed.bldg.winWidth"), metres(w[0]), "winWidth", part("win", now->win, 0, 0.1, 0.4)));
    box.append(stepRow(shell, shell.phrase("ed.bldg.winHeight"), metres(w[1]), "winHeight", part("win", now->win, 1, 0.1, 0.4)));
    box.append(stepRow(shell, shell.phrase("ed.bldg.winSill"), metres(w[2]), "winSill", part("win", now->win, 2, 0.1, 0.2)));
    box.append(stepRow(shell, shell.phrase("ed.bldg.winGap"), metres(w[3]), "winGap", part("win", now->win, 3, 0.1, 0.3)));
  }
  const auto arm = [&shell](const char* which) {
    return [&shell, which] {
      shell.moving = false;
      shell.things->arm(shell.things->tool == which ? "" : which);
      shell.refresh();
    };
  };
  {
    const dom::El acts2 = el("div", "ed-actions");
    const dom::El door = iconButton(std::string("ed-wide") + (shell.things && shell.things->tool == "door" ? " on" : ""), "", shell.phrase("ed.bldg.door"), "", arm("door"));
    door.dataset("act", "door");
    const dom::El balc = iconButton(std::string("ed-wide") + (shell.things && shell.things->tool == "balcony" ? " on" : ""), "", shell.phrase("ed.bldg.balcony"), "", arm("balcony"));
    balc.dataset("act", "balcony");
    // (B2) a shop front on the ground storey
    const dom::El shop = iconButton(std::string("ed-wide") + (shell.things && shell.things->tool == "shop" ? " on" : ""), "", shell.phrase("ed.bldg.shop"), "", arm("shop"));
    shop.dataset("act", "shop");
    acts2.append(door, balc, shop);
    box.append(acts2);
  }
  if (now->door) {
    const auto& d = *now->door;
    box.append(stepRow(shell, shell.phrase("ed.bldg.doorWidth"), metres(d[2]), "doorWidth", part("door", now->door, 2, 0.1, 0.7)));
    box.append(stepRow(shell, shell.phrase("ed.bldg.doorHeight"), metres(d[3]), "doorHeight", part("door", now->door, 3, 0.1, 1.8)));
    const int steps = now->steps;
    box.append(stepRow(shell, shell.phrase("ed.bldg.steps"), std::to_string(steps), "steps", [&ed, steps](int by) {
      Json m = Json::makeObject();
      m.set("steps", Json(std::clamp(steps + by, 0, 6)));
      changeBuilding(ed, m, "ed.step.facade");
    }));
    const dom::El gone = iconButton("ed-wide", "delete", shell.phrase("ed.bldg.doorRemove"), "", [&ed] {
      Json m = Json::makeObject();
      m.set("door", Json());
      m.set("steps", Json(0));
      changeBuilding(ed, m, "ed.step.facade");
    });
    gone.dataset("act", "doorRemove");
    box.append(gone);
  }
  if (now->balc) {
    const auto& b = *now->balc;
    box.append(stepRow(shell, shell.phrase("ed.bldg.balcWidth"), metres(b[2]), "balcWidth", part("balc", now->balc, 2, 0.5, 1.0)));
    box.append(stepRow(shell, shell.phrase("ed.bldg.balcDepth"), metres(b[3]), "balcDepth", part("balc", now->balc, 3, 0.1, 0.6)));
    const dom::El gone = iconButton("ed-wide", "delete", shell.phrase("ed.bldg.balcRemove"), "", [&ed] {
      Json m = Json::makeObject();
      m.set("balc", Json());
      changeBuilding(ed, m, "ed.step.facade");
    });
    gone.dataset("act", "balcRemove");
    box.append(gone);
  }
  if (now->shop) {
    const auto& sf = *now->shop;
    box.append(stepRow(shell, shell.phrase("ed.bldg.shopWidth"), metres(sf[2]), "shopWidth", part("shop", now->shop, 2, 0.5, 1.0)));
    box.append(stepRow(shell, shell.phrase("ed.bldg.shopHeight"), metres(sf[3]), "shopHeight", part("shop", now->shop, 3, 0.1, 1.2)));
    const dom::El gone = iconButton("ed-wide", "delete", shell.phrase("ed.bldg.shopRemove"), "", [&ed] {
      Json m = Json::makeObject();
      m.set("shop", Json());
      changeBuilding(ed, m, "ed.step.facade");
    });
    gone.dataset("act", "shopRemove");
    box.append(gone);
  }
  // --- (B2, 2.4.0) the wall view: one wall flat, what is on it, what a tap puts there ---
  drawWallView(shell, box);
  inspector.append(box);
}

}  // namespace fs::ed
