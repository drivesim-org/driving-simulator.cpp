// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/building.h"
#include "editor/tools/garage.h"  // (2.6.x lane editor)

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
#include "editor/tools/facade.h"
#include "game/spawnplace.h"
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

// --- 2.6 fix (the look check: every house's sheet said Turn 15°, Length 0.5 m, Width 0.5 m – the steps, not the house) ---
/** a house's own measures: the direction of its longest side (0 … 179°, from east, anticlockwise seen from above), its length along that side and its width across */
struct HouseMeasures {
  double turn = 0, length = 0, width = 0;
};
HouseMeasures measuresOf(const std::vector<double>& p) {
  HouseMeasures m;
  const size_t n = p.size() / 2;
  if (n < 3) return m;
  double ux = 1, uz = 0, best = -1;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double dx = p[j * 2] - p[i * 2], dz = p[j * 2 + 1] - p[i * 2 + 1], l = std::hypot(dx, dz);
    if (l > best + 1e-6) {
      best = l;
      ux = dx / l;
      uz = dz / l;
    }
  }
  double lo = 1e300, hi = -1e300, lo2 = 1e300, hi2 = -1e300;
  for (size_t i = 0; i < n; i++) {
    const double t = p[i * 2] * ux + p[i * 2 + 1] * uz, u = -p[i * 2] * uz + p[i * 2 + 1] * ux;
    lo = std::min(lo, t);
    hi = std::max(hi, t);
    lo2 = std::min(lo2, u);
    hi2 = std::max(hi2, u);
  }
  m.length = hi - lo;
  m.width = hi2 - lo2;
  // (z runs south: anticlockwise seen from above is towards -z)
  double deg = std::atan2(-uz, ux) * 180 / 3.141592653589793;
  deg = std::fmod(std::fmod(deg, 180.0) + 180.0, 180.0);
  m.turn = std::round(deg) >= 180 ? 0 : std::round(deg);
  return m;
}
// --- 2.6 fix: end ---

/** (2.6.0) how many houses "A row of houses" adds (kept while the editor is open) */
int rowCount = 3;

/** (2.6.0) what "Add to this house" offers: the tool's name, its text */
const std::array<std::pair<const char*, const char*>, 6> ADDITIONS{{{"door", "ed.b26.addDoor"}, {"window", "ed.b26.addWindow"}, {"balcony", "ed.b26.addBalcony"}, {"steps", "ed.b26.addSteps"},
                                                                   {"garage", "ed.b26.addGarage"}, {"shop", "ed.b26.addShop"}}};

}  // namespace

std::string houseTapHint(const Shell& shell, const std::string& what) {
  if (what == "pick") return shell.phrase("ed.hint.wall");
  if (what == "split") return shell.phrase("ed.b26.hintSplit");
  if (what == "steps") return shell.phrase("ed.b26.hintSteps");
  return shell.phrase("ed.b26.hintAdd");
}

void houseTap(Shell& shell, const std::string& what, double cx, double cy) {
  Editor& ed = *shell.editor();
  const std::optional<BuildingSpec> spec = buildingNow(ed);
  const ShellHost& host = shell.hostOf();
  if (!spec || spec->p.size() < 6 || !host.camera) {
    shell.refresh();
    return;
  }
  const dom::Rect r = host.canvas.getBoundingClientRect();
  if (r.width == 0 || r.height == 0) return;
  Raycaster ray;
  ray.setFromCamera(Vector2(((cx - r.left) / r.width) * 2 - 1, -((cy - r.top) / r.height) * 2 + 1), *host.camera);
  const Vector3& o = ray.ray.origin;
  const Vector3& d = ray.ray.direction;
  // the building's foot: the lowest ground at its corners
  const size_t n = spec->p.size() / 2;
  double base = 1e300;
  for (size_t i = 0; i < n; i++)
    if (const double g = host.heightAt ? host.heightAt(spec->p[i * 2], spec->p[i * 2 + 1]) : JS_NAN; g == g) base = std::min(base, g);
  // the wall the tap's ray meets first, from outside: where along it, how high above its foot
  long wall = -1;
  double u = 0, v = 0, nearest = 1e300;
  if (base < 1e299)
    for (size_t i = 0; i < n; i++) {
      const size_t j = (i + 1) % n;
      const double ax = spec->p[i * 2], az = spec->p[i * 2 + 1], bx = spec->p[j * 2], bz = spec->p[j * 2 + 1], L = std::hypot(bx - ax, bz - az);
      if (L < 0.3) continue;
      const double nx = -(bz - az) / L, nz = (bx - ax) / L, facing = d.x * nx + d.z * nz;
      if (facing > -1e-6) continue;
      const double t = ((ax - o.x) * nx + (az - o.z) * nz) / facing;
      if (t <= 0 || t >= nearest) continue;
      const double hx = o.x + d.x * t, hy = o.y + d.y * t, hz = o.z + d.z * t;
      const double along = ((hx - ax) * (bx - ax) + (hz - az) * (bz - az)) / L;
      const double foot = base + (spec->kept && i < spec->kept->foot.size() ? spec->kept->foot[i] : 0);
      if (along < 0 || along > L || hy < foot - 0.5 || hy > foot + wallHeight(*spec, i) + spec->r + 0.5) continue;
      nearest = t;
      wall = static_cast<long>(i);
      u = along;
      v = hy - foot;
    }
  if (wall < 0) {
    // (seen from above, or beside the house: the wall nearest to where the tap meets the ground, at a window's height)
    const std::optional<GroundPoint> g = host.heightAt ? rayGround(o.x, o.y, o.z, d.x, d.y, d.z, host.heightAt, 2500) : std::nullopt;
    size_t w = 0;
    if (!g || !nearestWall(*spec, g->x, g->z, w, u)) {
      shell.refresh();
      return;
    }
    wall = static_cast<long>(w);
    v = 1.6;
  }
  if (shell.things) shell.things->wall = wall;
  const size_t w = static_cast<size_t>(wall);
  if (what == "pick") {
    shell.refresh();
    return;
  }
  const bool done = what == "split" ? splitWall(ed, w, u) : tapWall(ed, w, what, u, v);
  if (!done) {
    shell.refresh();
    shell.say(shell.phrase(what == "steps" ? "ed.b26.noDoor" : what == "split" ? "ed.b26.noSplit" : "ed.wall.noFit"));
  }
}

void drawBuildingInspector(Shell& shell, const dom::El& inspector) {
  Editor& ed = *shell.editor();
  const std::optional<BuildingSpec> now = buildingNow(ed);
  if (!now) return;
  const dom::El box = el("div", "ed-building");
  // --- (2.6.0) first of all: what can be added to this house, one tap away – and the wall view ---
  {
    box.append(el("h4", "", shell.phrase("ed.b26.addTitle")));
    const dom::El adds = el("div", "ed-choices");
    adds.dataset("act", "addToHouse");
    for (const auto& [what, key] : ADDITIONS) {
      const std::string tool = std::string("b26:") + what;
      const bool on = shell.things && shell.things->tool == tool;
      const dom::El b = iconButton(std::string("ed-choice") + (on ? " on" : ""), "", shell.phrase(key), "", [&shell, tool, on] {
        shell.moving = false;
        shell.things->arm(on ? "" : tool);
        shell.refresh();
      });
      b.dataset("add", what);
      adds.append(b);
    }
    box.append(adds);
    box.append(el("small", "ed-muted", shell.phrase(now->keep ? "ed.b26.addHintKept" : "ed.b26.addHint")));
    const dom::El more = el("div", "ed-actions");
    const dom::El toWall = iconButton("ed-wide", "goto", shell.phrase("ed.b26.toWallView"), "", [box] {
      if (const dom::El at = box.querySelector("[data-act=wallPick]")) at.scrollIntoView();
    });
    toWall.dataset("act", "toWallView");
    const bool painting = shell.things && shell.things->tool == "b26:pick";
    const dom::El paint = iconButton(std::string("ed-wide") + (painting ? " on" : ""), "", shell.phrase("ed.b26.toPaint"), "", [&shell, painting] {
      shell.moving = false;
      shell.things->arm(painting ? "" : "b26:pick");
      shell.refresh();
    });
    paint.dataset("act", "toPaint");
    more.append(toWall, paint);
    box.append(more);
    // (a building of the map that was made anew: its measured walls and roof can come back)
    if (!now->keep && mapBuilding(ed)) {
      const dom::El keep = iconButton("ed-wide", "undo", shell.phrase("ed.b26.keepAgain"), "", [&ed, &shell] {
        if (!keepBuilding(ed)) shell.say(shell.phrase("ed.b26.keepNot"));
      });
      keep.dataset("act", "keepAgain");
      box.append(keep);
    }
  }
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
  // --- 2.6.x lane editor: a garage of the map (its walls painted as a garage's) made a real one – doors that open ---
  if (paintedGarage(ed)) {
    const dom::El real = iconButton("ed-wide ed-check", "kindModel", shell.phrase("ed.e26.garageReal"), "", [&ed, &shell] {
      if (!makeGarageReal(ed)) shell.say(shell.phrase("ed.e26.garageRealNot"));
      shell.refresh();
    });
    real.dataset("act", "garageReal");
    box.append(real, el("p", "ed-muted", shell.phrase("ed.e26.garageRealHint")));
  }
  // --- 2.6.x lane editor: end ---
  // (2.6 fix: the house's own direction and size; a step turns it by 15°, makes it half a metre longer or wider)
  const HouseMeasures hm = measuresOf(now->p);
  box.append(stepRow(shell, shell.phrase("ed.bldg.turn"), toFixed(hm.turn, 0) + "°", "turn", [&ed](int by) { turnBuilding(ed, 15.0 * by); }));
  // its size: along its long side and across it, half a metre a step
  box.append(stepRow(shell, shell.phrase("ed.bldg.length"), metres(std::round(hm.length * 10) / 10), "length", [&ed](int by) { resizeBuilding(ed, false, 0.5 * by); }));
  box.append(stepRow(shell, shell.phrase("ed.bldg.width"), metres(std::round(hm.width * 10) / 10), "width", [&ed](int by) { resizeBuilding(ed, true, 0.5 * by); }));
  // --- 2.6.x lane editor: windows and doors put on a wall by hand that no longer fit it (after a resize, a corner pulled) ---
  if (const std::vector<WallMisfit> bad = wallMisfits(*now); !bad.empty()) {
    const dom::El note = el("div", "ed-card ed-warn ed-bldg-misfit");
    note.append(el("p", "", shell.phrase("ed.e26.misfit.text", {{"n", static_cast<double>(bad.size())}})));
    const dom::El fix = el("div", "ed-actions ed-wrap");
    const dom::El fit = iconButton("ed-wide", "fix", shell.phrase("ed.e26.misfit.fit"), "", [&ed, &shell] {
      fitWalls(ed, false);
      shell.refresh();
    });
    fit.dataset("act", "fitWalls");
    const dom::El drop = iconButton("ed-wide", "delete", shell.phrase("ed.e26.misfit.drop"), "", [&ed, &shell] {
      fitWalls(ed, true);
      shell.refresh();
    });
    drop.dataset("act", "dropMisfits");
    fix.append(fit, drop);
    note.append(fix);
    box.append(note);
  }
  // --- 2.6.x lane editor: end ---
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
  // --- (2.6.0) a row of houses: this house again and again, wall to wall, out of the wall shown in the wall view ---
  {
    box.append(stepRow(shell, shell.phrase("ed.b26.rowCount"), std::to_string(rowCount), "rowCount", [&shell](int by) {
      rowCount = std::clamp(rowCount + by, 1, 24);
      shell.refresh();
    }));
    const long side = shell.things ? shell.things->wall : 0;
    const size_t walls = now->p.size() / 2;
    const size_t wall = side >= 0 && static_cast<size_t>(side) < walls ? static_cast<size_t>(side) : 0;
    const dom::El row = iconButton("ed-wide", "", shell.phrase("ed.b26.rowAdd", {{"n", std::to_string(rowCount)}, {"wall", std::to_string(wall + 1)}}), "", [&ed, &shell, wall] {
      if (!rowOfHouses(ed, wall, rowCount)) shell.say(shell.phrase("ed.b26.rowNot"));
    });
    row.dataset("act", "rowAdd");
    box.append(row);
  }
  // --- the roof: its form, the ridge's height and way, what covers it and its colour ---
  box.append(el("h4", "", shell.phrase("ed.bldg.roof")));
  if (now->keep) box.append(el("small", "ed-muted", shell.phrase("ed.b26.roofKept")));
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
