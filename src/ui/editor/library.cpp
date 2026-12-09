// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/library.h"

#include "editor/tools/group.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "core/js.h"
#include "editor/schema.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/building_roof.h"
#include "editor/tools/facade.h"
#include "editor/tools/pattern.h"
#include "game/spawnplace.h"
#include "render/props.h"
#include "ui/editor/building.h"  // --- 2.6 lane b ---
#include "ui/editor/icons.h"
#include "ui/editor/shell.h"
#include "ui/editor/signs.h"

namespace fs::ed {

namespace {

using dom::el;

const double PI = 3.14159265358979323846;
/** a wood's spacings by density (m), and the kinds of each mix */
const double SPACINGS[3] = {4, 7, 12};
const std::vector<int> MIXES[5] = {{0}, {1}, {0, 0, 1}, {3}, {2}};
const char* const MIX_LABELS[5] = {"ed.tree.broadleaf", "ed.tree.conifer", "ed.forest.mixed", "ed.tree.fruit", "ed.tree.shrub"};
const char* const DENSITY_LABELS[3] = {"ed.forest.dense", "ed.forest.light", "ed.forest.single"};

/** the icon (ui/editor/icons.h) of a kind of thing, for the tiles that add it and the list */
const char* iconOf(const std::string& kind) {
  if (kind == "sign") return "kindSign";
  if (kind == "tree") return "kindTree";
  if (kind == "parked") return "kindCar";
  if (kind == "object:lamp") return "kindLamp";
  if (kind == "object:mirror") return "kindMirror";
  if (kind == "object:bench") return "kindBench";
  if (kind == "object:bin") return "kindBin";
  if (kind == "object:bollard") return "kindBollard";
  if (kind == "forest") return "kindForest";
  if (kind == "building") return "kindBuilding";
  if (kind == "paint") return "kindPaint";
  if (kind == "paste") return "copy";
  if (kind == "fill") return "fill";  // (lane F, B5)
  return "";
}

std::string kindOf(const Thing& t) { return t.kind == "object" ? "object:" + t.label : t.kind; }

PickFilter filterOf(const Editor& ed) {
  PickFilter f;
  f.signs = ed.layerShown("signs");
  f.objects = ed.layerShown("objects");
  f.trees = ed.layerShown("trees");
  f.cars = ed.layerShown("cars");
  f.buildings = ed.layerShown("buildings");
  return f;
}

bool inPolygon(const std::vector<std::array<double, 2>>& poly, double x, double y) {
  bool in = false;
  for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
    if ((poly[i][1] > y) != (poly[j][1] > y) && x < (poly[j][0] - poly[i][0]) * (y - poly[i][1]) / (poly[j][1] - poly[i][1]) + poly[i][0]) in = !in;
  }
  return in;
}

}  // namespace

ThingsUi::ThingsUi(Shell& shell) : shell_(shell) {
  trace_ = el("div", "ed-trace");
  trace_.hidden(true);
}

void ThingsUi::arm(const std::string& which) {
  tool = tool == which ? std::string() : which;
  roadSide = -1;
  path_.clear();
  house.clear();
  drawTrace();
  drawHouse();
}

std::string ThingsUi::hint() const {
  if (tool.rfind("b26:", 0) == 0) return houseTapHint(shell_, tool.substr(4));  // --- 2.6 lane b ---
  if (tool == "box") return shell_.phrase("ed.hint.box");
  if (tool == "lasso") return shell_.phrase("ed.hint.lasso");
  if (tool == "forest") return shell_.phrase(fillWhat == "tree" ? "ed.hint.forest" : "ed.hint.fill");
  if (tool == "line") return shell_.phrase(roadSide >= 0 ? "ed.hint.lineRoad" : "ed.hint.line");
  if (tool == "paste") return shell_.phrase("ed.hint.paste");
  if (tool == "corner") return shell_.phrase("ed.hint.corner");
  if (tool == "door") return shell_.phrase("ed.hint.door");
  if (tool == "balcony") return shell_.phrase("ed.hint.balcony");
  if (tool == "shop") return shell_.phrase("ed.hint.shop");
  if (tool == "wall") return shell_.phrase("ed.hint.wall");
  if (tool == "house") return shell_.phrase(house.size() >= 6 ? "ed.hint.houseMore" : "ed.hint.house");
  return std::string();
}

bool ThingsUi::project(double x, double y, double z, double& cx, double& cy) const {
  Vector3 p(x, y, z);
  p.project(*shell_.hostOf().camera);
  if (p.z > 1) return false;
  const dom::Rect r = shell_.hostOf().canvas.getBoundingClientRect();
  cx = r.left + ((p.x + 1) / 2) * r.width;
  cy = r.top + ((1 - p.y) / 2) * r.height;
  return true;
}

bool ThingsUi::ground(double cx, double cy, std::array<double, 3>& out) const {
  const dom::Rect r = shell_.hostOf().canvas.getBoundingClientRect();
  if (r.width == 0 || r.height == 0) return false;
  Raycaster ray;
  ray.setFromCamera(Vector2(((cx - r.left) / r.width) * 2 - 1, -((cy - r.top) / r.height) * 2 + 1), *shell_.hostOf().camera);
  const Vector3& o = ray.ray.origin;
  const Vector3& d = ray.ray.direction;
  const std::optional<GroundPoint> g = rayGround(o.x, o.y, o.z, d.x, d.y, d.z, shell_.hostOf().heightAt, 2500);
  if (!g) return false;
  out = {g->x, g->y, g->z};
  return true;
}

dom::El ThingsUi::stepper(const std::string& label, const std::string& value, std::function<void(int)> by) {
  const dom::El row = el("div", "ed-line");
  const dom::El ctl = el("div", "ed-ctl");
  ctl.append(shell_.makeButton("ed-step", "−", "", [by] { by(-1); }), el("output", "", value), shell_.makeButton("ed-step", "+", "", [by] { by(1); }));
  row.append(el("label", "", label), ctl);
  return row;
}

// --- the panels -----------------------------------------------------------------------------------------------

void ThingsUi::drawAdd(const dom::El& panel) {
  panel.append(el("h3", "", shell_.phrase("ed.add")));
  const dom::El grid = el("div", "ed-kinds");
  const auto place = [this](const std::string& kind, Json v) {
    return [this, kind, v] {
      // (where the view looks: in the middle of the picture)
      shell_.closePanel();
      shell_.editor()->others.clear();
      shell_.editor()->add(kind, shell_.view.x, shell_.view.z, v);
      shell_.refresh();
    };
  };
  const auto tile = [&](const std::string& kind, const std::string& label, std::function<void()> run) {
    const dom::El b = shell_.makeButton("ed-kind", "", "", std::move(run));
    b.dataset("kind", kind);
    b.append(icon(iconOf(kind)), el("span", "", label));
    grid.append(b);
  };
  tile("sign", shell_.phrase(kindLabel("sign")), place("sign", Json()));
  for (const std::string& k : propKinds()) {
    Json v = Json::makeObject();
    v.set("k", Json(k));
    tile("object:" + k, shell_.phrase("ed.object." + k), place("object", v));
  }
  tile("tree", shell_.phrase(kindLabel("tree")), place("tree", Json()));
  tile("parked", shell_.phrase(kindLabel("parked")), place("parked", Json()));
  // (B1: a new house – its outline tapped on the ground or on the picture from the air)
  tile("building", shell_.phrase("ed.add.house"), [this] {
    shell_.closePanel();
    shell_.editor()->select(std::nullopt);
    arm("house");
    shell_.refresh();
  });
  tile("forest", shell_.phrase("ed.add.forest"), [this] {
    shell_.closePanel();
    fillWhat = "tree";
    arm("forest");
    shell_.refresh();
  });
  // (lane F, B5: the same tool fills an area with other things – lamps, bollards, benches … or what was copied)
  tile("fill", shell_.phrase("ed.add.fill"), [this] {
    shell_.closePanel();
    if (fillWhat == "tree") fillWhat = "object:bollard";
    arm("forest");
    shell_.refresh();
  });
  if (!clipboard.empty())
    tile("paste", shell_.phrase("ed.paste"), [this] {
      shell_.closePanel();
      arm("paste");
      shell_.refresh();
    });
  if (addMore) addMore(grid);  // (lane F)
  panel.append(grid);
}

void ThingsUi::drawTool(const dom::El& panel) {
  if (tool == "forest") {
    panel.append(el("h3", "", shell_.phrase(fillWhat == "tree" ? "ed.add.forest" : "ed.add.fill")));
    // --- lane F (B5): what goes into the area ---
    {
      const dom::El what = el("div", "ed-choices ed-fill-what");
      what.dataset("set", "fillWhat");
      std::vector<std::pair<std::string, std::string>> kinds = {{"tree", "ed.kind.tree"}};
      for (const std::string& k : propKinds()) kinds.emplace_back("object:" + k, "ed.object." + k);
      kinds.emplace_back("parked", "ed.kind.parked");
      if (!clipboard.empty()) kinds.emplace_back("copy", "ed.fill.copy");
      if (setPanel && setFill) kinds.emplace_back("set", "ed.g26.fill.title");  // (2.6 lane g: random things of a set)
      for (const auto& [id, label] : kinds) {
        const dom::El b = shell_.makeButton(std::string("ed-choice") + (fillWhat == id ? " on" : ""), shell_.phrase(label), "", [this, id] {
          fillWhat = id;
          shell_.refresh();
        });
        b.dataset("what", id);
        what.append(b);
      }
      panel.append(what);
    }
    // --- 2.6 lane g --- (random things of a set: how many, which, how – its own panel)
    if (fillWhat == "set" && setPanel) {
      setPanel(panel);
      panel.append(shell_.makeButton("ed-wide", shell_.phrase("ed.cancel"), "", [this] {
        arm("");
        shell_.refresh();
      }));
      return;
    }
    // --- 2.6 lane g: end ---
    if (fillWhat != "tree") {
      const dom::El sp = stepper(shell_.phrase("ed.repeat.spacing"), jsNumberText(fillSpacing) + " m", [this](int by) {
        fillSpacing = std::clamp(fillSpacing + by * (fillSpacing >= 10 ? 2.0 : fillSpacing >= 3 ? 1.0 : 0.5), 1.0, 100.0);
        shell_.refresh();
      });
      sp.dataset("set", "fillSpacing");
      const dom::El layout = el("div", "ed-choices");
      layout.dataset("set", "fillLayout");
      for (const bool r : {true, false}) {
        const dom::El b = shell_.makeButton(std::string("ed-choice") + (fillRows == r ? " on" : ""), shell_.phrase(r ? "ed.fill.rows" : "ed.fill.scatter"), "", [this, r] {
          fillRows = r;
          shell_.refresh();
        });
        b.dataset("rows", r ? "1" : "0");
        layout.append(b);
      }
      const dom::El jit = el("div", "ed-choices");
      jit.dataset("set", "fillJitter");
      const char* const JITTER[3] = {"ed.fill.exact", "ed.fill.little", "ed.fill.much"};
      for (int i = 0; i < 3; i++)
        jit.append(shell_.makeButton(std::string("ed-choice") + (fillJitter == i ? " on" : ""), shell_.phrase(JITTER[i]), "", [this, i] {
          fillJitter = i;
          shell_.refresh();
        }));
      const dom::El turn = stepper(shell_.phrase("ed.paste.turn"), jsNumberText(fillTurn) + "°", [this](int by) {
        fillTurn = std::fmod(fillTurn + by * 15 + 360, 360);
        shell_.refresh();
      });
      turn.dataset("set", "fillTurn");
      panel.append(sp, layout);
      if (fillRows) panel.append(jit, turn);
      panel.append(shell_.makeButton("ed-wide", shell_.phrase("ed.cancel"), "", [this] {
        arm("");
        shell_.refresh();
      }));
      return;
    }
    // --- lane F: end ---
    const dom::El dens = el("div", "ed-choices");
    dens.dataset("set", "density");
    for (int i = 0; i < 3; i++)
      dens.append(shell_.makeButton(std::string("ed-choice") + (density == i ? " on" : ""), shell_.phrase(DENSITY_LABELS[i]), "", [this, i] {
        density = i;
        shell_.refresh();
      }));
    const dom::El kinds = el("div", "ed-choices");
    kinds.dataset("set", "mix");
    for (int i = 0; i < 5; i++)
      kinds.append(shell_.makeButton(std::string("ed-choice") + (mix == i ? " on" : ""), shell_.phrase(MIX_LABELS[i]), "", [this, i] {
        mix = i;
        shell_.refresh();
      }));
    panel.append(dens, kinds);
  } else if (tool == "line") {
    panel.append(el("h3", "", shell_.phrase("ed.repeat")));
    panel.append(stepper(shell_.phrase("ed.repeat.spacing"), jsNumberText(spacing) + " m", [this](int by) {
      const double step = spacing >= 10 ? 5 : 1;
      spacing = std::clamp(spacing + by * step, 1.0, 200.0);
      shell_.refresh();
    }));
    // … or along the road they stand at, without a tap: on their side, on the other, on both in turn
    const dom::El road = el("div", "ed-row");
    road.dataset("set", "road");
    road.append(el("label", "", shell_.phrase("ed.repeat.road")));
    const dom::El sides = el("div", "ed-choices");
    const char* const SIDES[3] = {"ed.repeat.same", "ed.repeat.other", "ed.repeat.both"};
    for (int i = 0; i < 3; i++) {
      // (a side chosen: the tap that follows says where the copies along the road end – nothing is put down before)
      const dom::El b = shell_.makeButton(std::string("ed-choice") + (roadSide == i ? " on" : ""), shell_.phrase(SIDES[i]), "", [this, i] {
        roadSide = roadSide == i ? -1 : i;
        shell_.refresh();
      });
      b.dataset("side", std::to_string(i));
      sides.append(b);
    }
    road.append(sides);
    panel.append(road);
  } else if (tool == "house") {
    // (B1) the new house: how many corners so far, its storeys and roof; the last corner taken back; finished
    panel.append(el("h3", "", shell_.phrase("ed.add.house")));
    panel.append(el("p", "ed-muted", shell_.phrase("ed.house.corners") + ": " + std::to_string(house.size() / 2)));
    const dom::El st = stepper(shell_.phrase("ed.bldg.storeys"), std::to_string(houseStoreys), [this](int by) {
      houseStoreys = std::clamp(houseStoreys + by, 1, 40);
      shell_.refresh();
    });
    st.dataset("set", "storeys");
    panel.append(st);
    const dom::El roofs = el("div", "ed-choices");
    roofs.dataset("set", "roof");
    // (2.4.0: every roof the editor makes – a form the outline cannot have comes out flat, as a house of five corners did)
    for (const std::string& form : roofForms()) {
      const dom::El b = shell_.makeButton(std::string("ed-choice") + (houseRoof == form ? " on" : ""), shell_.phrase("ed.roof." + form), "", [this, form] {
        houseRoof = form;
        shell_.refresh();
      });
      b.dataset("form", form);
      roofs.append(b);
    }
    panel.append(roofs);
    const dom::El acts = el("div", "ed-actions");
    const dom::El back = iconButton("ed-wide", "undo", shell_.phrase("ed.house.back"), "", [this] {
      if (house.size() >= 2) house.resize(house.size() - 2);
      drawHouse();
      shell_.refresh();
    });
    back.dataset("act", "houseBack");
    back.disabled(house.empty());
    const dom::El done = iconButton("ed-wide", "tickOn", shell_.phrase("ed.house.finish"), "", [this] {
      Editor& e = *shell_.editor();
      const std::vector<double> taps = house;
      if (!addBuilding(e, taps, houseStoreys, houseRoof)) {
        shell_.say(shell_.phrase("ed.house.not"));
        return;
      }
      arm("");
      shell_.refresh();
    });
    done.dataset("act", "houseFinish");
    done.disabled(house.size() < 6);
    acts.append(back, done);
    panel.append(acts);
    panel.append(el("small", "ed-muted", shell_.phrase("ed.house.aerial")));
  } else if (tool == "paste") {
    panel.append(el("h3", "", shell_.phrase("ed.paste")));
    const dom::El row = stepper(shell_.phrase("ed.paste.turn"), jsNumberText(pasteTurn) + "°", [this](int by) {
      pasteTurn = std::fmod(pasteTurn + by * 15 + 360, 360);
      shell_.refresh();
    });
    row.dataset("set", "turn");
    panel.append(row);
  }
  if (!tool.empty())
    panel.append(shell_.makeButton("ed-wide", shell_.phrase("ed.cancel"), "", [this] {
      arm("");
      shell_.refresh();
    }));
}

void ThingsUi::drawSelect(const dom::El& panel) {
  Editor& ed = *shell_.editor();
  panel.append(el("h3", "", shell_.phrase("ed.select")));
  const dom::El many = iconButton(std::string("ed-wide ed-check") + (ed.adding ? " on" : ""), ed.adding ? "tickOn" : "tickOff", shell_.phrase("ed.select.adding"), "", [this] {
    shell_.editor()->adding = !shell_.editor()->adding;
    shell_.refresh();
  });
  many.dataset("tool", "adding");
  panel.append(many);
  const auto armed = [&](const char* which, const char* icon, const char* label) {
    const dom::El b = iconButton(std::string("ed-wide ed-check") + (tool == which ? " on" : ""), icon, shell_.phrase(label), "", [this, which = std::string(which)] {
      shell_.closePanel();
      arm(which);
      shell_.refresh();
    });
    b.dataset("tool", which);
    panel.append(b);
  };
  armed("box", "select", "ed.select.box");
  armed("lasso", "lasso", "ed.select.lasso");
  // --- 2.6 lane p: what a box or a lasso takes beside the things; what can be done with several ---
  {
    const dom::El solids = iconButton(std::string("ed-wide ed-check") + (boxSolids ? " on" : ""), boxSolids ? "tickOn" : "tickOff", shell_.phrase("ed.p26.select.solids"), "", [this] {
      boxSolids = !boxSolids;
      shell_.refresh();
    });
    solids.dataset("tool", "solids");
    panel.append(solids);
    panel.append(el("small", "ed-muted ed-select-what", shell_.phrase("ed.p26.select.what")));
  }
  // --- 2.6 lane p: end ---
  if (ed.selected && placedKind(ed.selected->kind)) {
    const auto like = [this](double radius) {
      return [this, radius] {
        Editor& e = *shell_.editor();
        if (!e.selected) return;
        shell_.closePanel();
        choose(e, thingsLike(e.world(), *e.selected, radius), e.adding);
      };
    };
    const dom::El near = iconButton("ed-wide ed-check", "alike", shell_.phrase("ed.select.likeNear"), "", like(150));
    near.dataset("tool", "likeNear");
    const dom::El all = iconButton("ed-wide ed-check", "alike", shell_.phrase("ed.select.likeAll"), "", like(0));
    all.dataset("tool", "likeAll");
    panel.append(near, all);
  }
  if (ed.selected) {
    const dom::El none = iconButton("ed-wide ed-check", "close", shell_.phrase("ed.select.none"), "", [this] {
      shell_.closePanel();
      choose(*shell_.editor(), {});
    });
    none.dataset("tool", "none");
    panel.append(none);
  }
}

void ThingsUi::drawHidden(const dom::El& panel) {
  Editor& ed = *shell_.editor();
  const std::vector<HiddenThing> hidden = hiddenThings(ed);
  panel.append(el("h3", "", shell_.phrase("ed.hidden") + " · " + std::to_string(hidden.size())));
  const dom::El back = iconButton("ed-wide ed-check", "list", shell_.phrase("ed.list"), "", [this] {
    listHidden = false;
    shell_.refresh();
  });
  back.dataset("tool", "here");
  panel.append(back);
  panel.append(el("p", "ed-muted", shell_.phrase(hidden.empty() ? "ed.hidden.none" : "ed.hidden.hint")));
  if (hidden.empty()) return;
  const dom::El all = iconButton("ed-wide ed-check", "show", shell_.phrase("ed.hidden.showAll"), "", [this] {
    Editor& e = *shell_.editor();
    if (!showHidden(e, hiddenThings(e))) shell_.refresh();
  });
  all.dataset("act", "showAll");
  panel.append(all);
  const dom::El list = el("div", "ed-list");
  size_t shown = 0;
  for (const HiddenThing& h : hidden) {
    if (++shown > 60) break;
    const std::string kind = h.ref.k == "object" ? "object:" + h.ref.code : h.ref.k;
    // (a sign is named by its top plate, everything else by what it is)
    const std::string name = h.ref.k == "sign" && !h.ref.code.empty() ? h.ref.code : shell_.phrase(kindLabel(kind));
    const dom::El row = el("div", "ed-hidden-row");
    const dom::El go = shell_.makeButton("ed-wide ed-list-row", "", "", [this, h] {
      if (!(h.x == h.x)) return;
      // (the view goes to where it stood)
      shell_.lookAt(h.x, h.z);
    });
    go.dataset("act", "go");
    go.append(icon(iconOf(kind)), el("span", "", name));
    const dom::El show = iconButton("ed-step", "show", "", shell_.phrase("ed.hidden.show"), [this, h] {
      if (!showHidden(*shell_.editor(), {h})) shell_.refresh();
    });
    show.dataset("act", "show");
    const dom::El del = iconButton("ed-step ed-danger", "delete", "", shell_.phrase("ed.hidden.delete"), [this, h] {
      if (!deleteHidden(*shell_.editor(), {h})) shell_.refresh();
    });
    del.dataset("act", "delete");
    row.append(go, show, del);
    list.append(row);
  }
  panel.append(list);
}

void ThingsUi::drawList(const dom::El& panel) {
  Editor& ed = *shell_.editor();
  if (listHidden) {
    drawHidden(panel);
    return;
  }
  panel.append(el("h3", "", shell_.phrase("ed.list")));
  // (what is hidden for now has a list of its own)
  {
    const dom::El hidden = iconButton("ed-wide ed-check", "hide", shell_.phrase("ed.hidden") + " · " + std::to_string(hiddenThings(ed).size()), "", [this] {
      listHidden = true;
      shell_.refresh();
    });
    hidden.dataset("tool", "hidden");
    panel.append(hidden);
  }
  const std::vector<Thing> near = thingsNear(ed.world(), filterOf(ed), shell_.view.x, shell_.view.z, 150, 400);
  // the kinds that are there, each with how many
  std::vector<std::pair<std::string, int>> kinds;
  for (const Thing& t : near) {
    const std::string k = kindOf(t);
    auto it = std::find_if(kinds.begin(), kinds.end(), [&](const auto& e) { return e.first == k; });
    if (it == kinds.end()) kinds.emplace_back(k, 1);
    else it->second++;
  }
  const dom::El chips = el("div", "ed-choices ed-list-kinds");
  const auto chip = [&](const std::string& kind, const std::string& label) {
    const dom::El b = shell_.makeButton(std::string("ed-choice") + (listKind == kind ? " on" : ""), label, "", [this, kind] {
      listKind = kind;
      shell_.refresh();
    });
    b.dataset("kind", kind);
    chips.append(b);
  };
  chip("", shell_.phrase("ed.signs.all") + " · " + std::to_string(near.size()));
  for (const auto& [kind, n] : kinds) chip(kind, shell_.phrase(kindLabel(kind)) + " · " + std::to_string(n));
  panel.append(chips);
  if (near.empty()) panel.append(el("p", "ed-muted", shell_.phrase("ed.list.none")));
  // … and all of the kind shown selected at once
  if (!listKind.empty())
    panel.append(shell_.makeButton("ed-wide", shell_.phrase("ed.list.all"), "", [this] {
      Editor& e = *shell_.editor();
      std::vector<Thing> of;
      for (Thing& t : thingsNear(e.world(), filterOf(e), shell_.view.x, shell_.view.z, 150, 400))
        if (kindOf(t) == listKind) of.push_back(std::move(t));
      choose(e, std::move(of));
    }));
  const dom::El list = el("div", "ed-list");
  size_t shown = 0;
  for (const Thing& t : near) {
    if (!listKind.empty() && kindOf(t) != listKind) continue;
    if (++shown > 60) break;
    const double far = std::hypot(t.x - shell_.view.x, t.z - shell_.view.z);
    const std::string name = t.kind == "sign" ? t.label : shell_.phrase(kindLabel(kindOf(t)));
    const dom::El row = shell_.makeButton("ed-wide ed-list-row", "", "", [this, t] {
      Editor& e = *shell_.editor();
      choose(e, {t}, e.adding);
      // (the view goes to it)
      shell_.view.x = t.x;
      shell_.view.z = t.z;
      shell_.view.y = t.y;
      shell_.refresh();
    });
    row.append(icon(iconOf(kindOf(t))), el("span", "", name), el("small", "ed-muted", jsNumberText(std::round(far)) + " m"));
    list.append(row);
  }
  panel.append(list);
}

// --- the inspector ----------------------------------------------------------------------------------------------

void ThingsUi::drawOne(const dom::El& inspector) {
  const dom::El acts = el("div", "ed-more-actions");
  const auto act = [&](const char* id, const char* pic, const std::string& label, std::function<void()> run) {
    const dom::El b = iconButton("ed-wide", pic, label, "", std::move(run));
    b.dataset("act", id);
    acts.append(b);
  };
  act("copy", "copy", shell_.phrase("ed.copy"), [this] {
    clipboard = copyThings(chosen(*shell_.editor()));
    // (copied again while the copy's tool is armed: it stays armed, with the new copy)
    tool.clear();
    arm("paste");
    shell_.refresh();
  });
  act("repeat", "repeat", shell_.phrase("ed.repeat"), [this] {
    arm("line");
    shell_.refresh();
  });
  act("hide", "hide", shell_.phrase("ed.hide"), [this] { hideThings(*shell_.editor(), chosen(*shell_.editor())); });
  inspector.append(acts);
  if (oneMore) oneMore(inspector);  // (lane F)
}

void ThingsUi::drawBaked(const dom::El& inspector) {
  Editor& ed = *shell_.editor();
  if (!ed.selected) return;
  const bool paint = ed.selected->kind == "edge";
  const dom::El box = el("div", "ed-baked");
  box.dataset("baked", paint ? "paint" : "building");
  if (paint) {
    box.append(stepper(shell_.phrase("ed.paint.title"), jsNumberText(paintRadius) + " m", [this](int by) {
      paintRadius = std::clamp(paintRadius + by, 1.0, 15.0);
      shell_.refresh();
    }));
  } else {
    box.append(el("p", "ed-muted", shell_.phrase("ed.baked.hint")));
  }
  // (the thing meant: the building itself, or the paint round where the road was tapped)
  const auto meant = [this]() -> std::optional<Thing> {
    const Editor& e = *shell_.editor();
    if (!e.selected) return std::nullopt;
    if (e.selected->kind == "edge") {
      Thing t = paintThing(e.selected->x, e.selected->y, e.selected->z, paintRadius);
      t.label = shell_.phrase(kindLabel("paint"));
      return t;
    }
    Thing t = *e.selected;
    t.label = shell_.phrase(kindLabel("building"));
    return t;
  };
  const dom::El acts = el("div", "ed-actions");
  const dom::El hide = iconButton("ed-wide", "hide", shell_.phrase("ed.hide"), "", [this, meant] {
    if (const std::optional<Thing> t = meant()) hideThings(*shell_.editor(), {*t});
  });
  hide.dataset("act", "hideBaked");
  const dom::El del = iconButton("ed-wide ed-danger", "delete", shell_.phrase("ed.delete"), "", [this, meant] {
    if (const std::optional<Thing> t = meant()) removeThings(*shell_.editor(), {*t});
  });
  del.dataset("act", "deleteBaked");
  acts.append(hide, del);
  box.append(acts);
  if (paint) box.append(el("small", "ed-muted", shell_.phrase("ed.paint.hint")));
  inspector.append(box);
}

void ThingsUi::drawMany(const dom::El& inspector) {
  Editor& ed = *shell_.editor();
  const std::vector<Thing> things = chosen(ed);
  const dom::El head = el("div", "ed-head");
  head.append(el("strong", "", shell_.phrase("ed.many", {{"n", static_cast<double>(things.size())}})), iconButton("ed-small", "close", "", shell_.phrase("ed.cancel"), [this] { choose(*shell_.editor(), {}); }));
  inspector.append(head);
  // what they are: each kind with how many
  {
    std::vector<std::pair<std::string, int>> kinds;
    for (const Thing& t : things) {
      const std::string k = kindOf(t);
      auto it = std::find_if(kinds.begin(), kinds.end(), [&](const auto& e) { return e.first == k; });
      if (it == kinds.end()) kinds.emplace_back(k, 1);
      else it->second++;
    }
    std::string said;
    for (const auto& [kind, n] : kinds) said += (said.empty() ? "" : " · ") + shell_.phrase(kindLabel(kind)) + " " + std::to_string(n);
    inspector.append(el("p", "ed-muted ed-many-kinds", said));
  }
  const dom::El acts = el("div", "ed-actions");
  const auto act = [&](const char* id, const std::string& cls, const char* pic, const std::string& label, std::function<void()> run) {
    const dom::El b = iconButton("ed-wide " + cls, pic, label, "", std::move(run));
    b.dataset("act", id);
    acts.append(b);
  };
  act("move", shell_.moving ? "on" : "", "move", shell_.phrase("ed.move"), [this] {
    shell_.moving = !shell_.moving;
    shell_.refresh();
  });
  act("copy", "", "copy", shell_.phrase("ed.copy"), [this] {
    clipboard = copyThings(chosen(*shell_.editor()));
    // (copied again while the copy's tool is armed: it stays armed, with the new copy)
    tool.clear();
    arm("paste");
    shell_.refresh();
  });
  act("repeat", "", "repeat", shell_.phrase("ed.repeat"), [this] {
    arm("line");
    shell_.refresh();
  });
  const dom::El acts2 = el("div", "ed-actions");
  const auto act2 = [&](const char* id, const std::string& cls, const char* pic, const std::string& label, std::function<void()> run) {
    const dom::El b = iconButton("ed-wide " + cls, pic, label, "", std::move(run));
    b.dataset("act", id);
    acts2.append(b);
  };
  act2("rows", "", "rows", shell_.phrase("ed.rows"), [this] {
    Editor& e = *shell_.editor();
    repeatGrid(e, chosen(e), columns, rows, spacing, spacing);
  });
  act2("hide", "", "hide", shell_.phrase("ed.hide"), [this] {
    Editor& e = *shell_.editor();
    const std::vector<Thing> all = chosen(e);
    choose(e, {});
    hideThings(e, all);
  });
  act2("delete", "ed-danger", "delete", shell_.phrase("ed.delete"), [this] {
    Editor& e = *shell_.editor();
    const std::vector<Thing> all = chosen(e);
    choose(e, {});
    removeThings(e, all);
  });
  inspector.append(acts, acts2);
  inspector.append(stepper(shell_.phrase("ed.repeat.spacing"), jsNumberText(spacing) + " m", [this](int by) {
    spacing = std::clamp(spacing + by * (spacing >= 10 ? 5 : 1), 1.0, 200.0);
    shell_.refresh();
  }));
  // signs among them: one plate replaced on every post that carries it (the catalogue says by what)
  {
    std::vector<std::string> plates;
    for (const Thing& t : things) {
      if (t.kind != "sign" || !t.editable() || !t.record.at("s").isArray()) continue;
      for (const Json& p : t.record.at("s").array)
        if (const std::string code = p.asStr(); !code.empty() && plates.size() < 8 && std::find(plates.begin(), plates.end(), code) == plates.end()) plates.push_back(code);
    }
    if (!plates.empty()) {
      const dom::El row = el("div", "ed-row");
      row.dataset("key", "plates");
      row.append(el("label", "", shell_.phrase("ed.plates.replace")));
      const dom::El set = el("div", "ed-choices");
      for (const std::string& code : plates) {
        // (the plate as the sign changer shows it – its picture – and its number under it; the browser look, round 2: numbers alone)
        const dom::El b = shell_.makeButton("ed-choice ed-plate", "", "", [this, code] { shell_.signs->chooseFor(code); });
        b.append(shell_.signs->picture(code, 40), el("small", "ed-plate-code", code));
        b.setAttribute("title", code);
        b.dataset("plate", code);
        set.append(b);
      }
      row.append(set);
      inspector.append(row);
    }
  }
  // what the things have in common: each property that every one of them has, with its value where it is the same
  std::vector<const Property*> common;
  if (!things.empty())
    for (const Property& p : propertiesOf(things[0].kind)) {
      if (p.type == PropType::Plates || p.type == PropType::Text) continue;
      bool all = true;
      for (const Thing& t : things) {
        bool has = false;
        for (const Property& q : propertiesOf(t.kind)) has = has || (q.key == p.key && q.type == p.type);
        all = all && has;
      }
      if (all) common.push_back(&p);
    }
  for (const Property* p : common) {
    const Json& first = patch::memberAt(things[0].record, p->key);
    bool same = true;
    for (const Thing& t : things) same = same && patch::sameValue(patch::memberAt(t.record, p->key), first);
    const std::string key = p->key;
    const dom::El row = el("div", "ed-row");
    row.dataset("key", key);
    row.append(el("label", "", shell_.phrase(p->label)));
    const std::string mixed = shell_.phrase("ed.mixed");
    if (p->type == PropType::Number || p->type == PropType::Angle) {
      const bool angle = p->type == PropType::Angle;
      const double step = angle ? 15 : p->step;
      const double shownValue = angle ? std::fmod(std::round((first.isNumber() ? first.number : 0) * 180 / PI) + 360, 360) : first.isNumber() ? first.number : 0;
      const dom::El ctl = el("div", "ed-ctl");
      // (each keeps what it has and goes up or down by the step: a row of trees of several heights stays one)
      const auto by = [this, key, angle, step](int dir) {
        Editor& e = *shell_.editor();
        setThings(e, chosen(e), key, Json(angle ? dir * step * PI / 180 : dir * step), true);
      };
      ctl.append(shell_.makeButton("ed-step", angle ? "⟳" : "−", "", [by] { by(-1); }), el("output", "", same ? jsNumberText(std::round(shownValue * 10) / 10) + (angle ? "°" : p->unit.empty() ? "" : " " + p->unit) : mixed),
                 shell_.makeButton("ed-step", angle ? "⟲" : "+", "", [by] { by(1); }));
      row.append(ctl);
    } else if (p->type == PropType::Choice) {
      const dom::El set = el("div", "ed-choices");
      for (const PropOption& o : p->options) {
        const bool is = same && (o.text.empty() ? first.isNumber() && first.number == o.value : first.isString() && first.str == o.text);
        const Json value = o.text.empty() ? Json(o.value) : Json(o.text);
        const dom::El b = shell_.makeButton(std::string("ed-choice") + (is ? " on" : ""), o.colour >= 0 ? std::string(is ? "✓" : "") : o.plain ? o.label : shell_.phrase(o.label), "", [this, key, value] {
          Editor& e = *shell_.editor();
          setThings(e, chosen(e), key, value);
        });
        if (o.colour >= 0) {
          char css[16];
          std::snprintf(css, sizeof css, "#%06x", static_cast<unsigned>(o.colour));
          b.style("background", css);
          b.toggleClass("ed-swatch", true);
        }
        set.append(b);
      }
      if (!same) row.append(el("small", "ed-muted", mixed));
      row.append(set);
    } else if (p->type == PropType::Toggle) {
      const bool is = same && (first.isNumber() ? first.number != 0 : first.isBool() && first.boolean);
      row.append(shell_.makeButton(std::string("ed-choice") + (same ? " ed-tick" : "") + (is ? " on" : ""), !same ? mixed : is ? "☑" : "☐", "", [this, key, is] {
        Editor& e = *shell_.editor();
        setThings(e, chosen(e), key, Json(is ? 0 : 1));
      }));
    }
    inspector.append(row);
  }
  if (manyMore) manyMore(inspector, things);  // (lane F)
}

// --- the fingers --------------------------------------------------------------------------------------------------

void ThingsUi::drawTrace() {
  if (!trace_.parentElement()) shell_.root.append(trace_);
  trace_.replaceChildren();
  trace_.hidden(path_.empty());
  if (path_.empty()) return;
  const dom::Rect u = shell_.hostOf().ui.getBoundingClientRect();
  if (tool == "box") {
    const double x0 = std::min(path_.front()[0], path_.back()[0]), x1 = std::max(path_.front()[0], path_.back()[0]);
    const double y0 = std::min(path_.front()[1], path_.back()[1]), y1 = std::max(path_.front()[1], path_.back()[1]);
    const dom::El box = el("div", "ed-trace-box");
    box.style("left", jsStr(x0 - u.left) + "px");
    box.style("top", jsStr(y0 - u.top) + "px");
    box.style("width", jsStr(x1 - x0) + "px");
    box.style("height", jsStr(y1 - y0) + "px");
    trace_.append(box);
    return;
  }
  // a lasso or an outline: its way as dots (at most a hundred and twenty of them)
  const size_t step = std::max<size_t>(1, path_.size() / 120);
  for (size_t i = 0; i < path_.size(); i += step) {
    const dom::El dot = el("div", "ed-trace-dot");
    dot.style("left", jsStr(path_[i][0] - u.left) + "px");
    dot.style("top", jsStr(path_[i][1] - u.top) + "px");
    trace_.append(dot);
  }
}

void ThingsUi::dragTo(double x0, double y0, double cx, double cy) {
  if (!draws()) return;
  if (path_.empty()) path_.push_back({x0, y0});
  // (a point every few pixels is enough)
  if (!path_.empty() && std::hypot(cx - path_.back()[0], cy - path_.back()[1]) < 6) return;
  if (tool == "box" && path_.size() >= 2) path_.back() = {cx, cy};
  else path_.push_back({cx, cy});
  drawTrace();
}

void ThingsUi::dragEnd(bool cancelled) {
  if (!draws()) return;
  if (!cancelled && path_.size() >= 2) finishDrag();
  path_.clear();
  drawTrace();
}

void ThingsUi::finishDrag() {
  Editor& ed = *shell_.editor();
  if (tool == "forest") {
    // the outline on the ground
    std::vector<double> outline;
    const size_t step = std::max<size_t>(1, path_.size() / 60);
    for (size_t i = 0; i < path_.size(); i += step) {
      std::array<double, 3> g{};
      if (ground(path_[i][0], path_[i][1], g)) outline.insert(outline.end(), {g[0], g[2]});
    }
    // (lane F, B5: other things than a wood – rows or scattered, the copy round each place)
    // --- 2.6 lane g --- (random things of a set: one operation, editor/tools/scatter.h)
    if (fillWhat == "set" && setFill) {
      tool.clear();
      if (!setFill(outline)) shell_.refresh();
      return;
    }
    // --- 2.6 lane g: end ---
    if (fillWhat != "tree") {
      FillSpec spec;
      spec.clips = fillWhat == "copy" ? clipboard : std::vector<Clip>{fillClip(fillWhat)};
      spec.spacing = fillSpacing;
      spec.rows = fillRows;
      spec.jitter = fillJitter == 0 ? 0 : fillJitter == 1 ? 0.15 : 0.35;
      spec.turn = fillTurn * PI / 180;
      spec.seed = static_cast<uint32_t>(ed.session.cursor * 7919 + 13);
      // (cars stand on the road: they may go there)
      spec.offRoads = fillWhat != "parked";
      tool.clear();
      if (!fillArea(ed, outline, spec)) {
        shell_.refresh();
        shell_.say(shell_.phrase("ed.fill.none"));
      }
      return;
    }
    TreeFill fill;
    fill.spacing = SPACINGS[std::clamp(density, 0, 2)];
    fill.kinds = MIXES[std::clamp(mix, 0, 4)];
    fill.low = mix == 3 ? 4 : 8;
    fill.high = mix == 3 ? 7 : 18;
    fill.seed = static_cast<uint32_t>(ed.session.cursor * 7919 + 13);
    tool.clear();
    if (!fillTrees(ed, outline, fill)) shell_.refresh();
    return;
  }
  std::vector<std::array<double, 2>> poly = path_;
  if (tool == "box") poly = {{path_.front()[0], path_.front()[1]}, {path_.back()[0], path_.front()[1]}, {path_.back()[0], path_.back()[1]}, {path_.front()[0], path_.back()[1]}};
  if (poly.size() < 3) return;
  std::vector<Thing> found = thingsInside(ed.world(), filterOf(ed), [&](double x, double y, double z) {
    double cx = 0, cy = 0;
    // (a thing is taken by its foot, or by a point a little above it: a tree's foot may be hidden)
    return (project(x, y, z, cx, cy) && inPolygon(poly, cx, cy)) || (project(x, y + 1.5, z, cx, cy) && inPolygon(poly, cx, cy));
  });
  // --- 2.6 lane p: the buildings and collision shapes whose middle the box holds ---
  if (boxSolids) {
    const std::array<double, 2> at = shell_.focus();
    for (Thing& t : solidsInside(ed.world(), at[0], at[1], 600, [&](double x, double y, double z) {
           double cx = 0, cy = 0;
           return project(x, y, z, cx, cy) && inPolygon(poly, cx, cy);
         }))
      found.push_back(std::move(t));
  }
  // --- 2.6 lane p: end ---
  tool.clear();
  choose(ed, std::move(found), ed.adding);
}

void ThingsUi::tapAt(double cx, double cy) {
  Editor& ed = *shell_.editor();
  // --- 2.6 lane b --- (a tool of the building's inspector – "Add to this house", a wall picked, its line: ui/editor/building.h)
  if (tool.rfind("b26:", 0) == 0) {
    const std::string what = tool.substr(4);
    tool.clear();
    houseTap(shell_, what, cx, cy);
    return;
  }
  // --- 2.6 lane b: end ---
  std::array<double, 3> g{};
  if (!ground(cx, cy, g)) return;
  const std::string which = tool;
  // (the copies may go down again and again; a line is drawn once)
  if (which == "paste") {
    pasteThings(ed, clipboard, g[0], g[2], pasteTurn * PI / 180);
  } else if (which == "line") {
    tool.clear();
    const int side = roadSide;
    roadSide = -1;
    if (side >= 0) {
      if (!repeatAlongRoad(ed, chosen(ed), spacing, side, g[0], g[2])) {
        shell_.refresh();
        shell_.say(shell_.phrase("ed.repeat.noRoad"));
      }
    } else if (!repeatAlong(ed, chosen(ed), g[0], g[2], spacing)) {
      shell_.refresh();
    }
  } else if (which == "corner") {
    // (B1: the corner of the selected building's outline nearest to the tap goes there – the tool stays armed for the next)
    const std::optional<BuildingSpec> b = buildingNow(ed);
    if (!b) {
      tool.clear();
      shell_.refresh();
      return;
    }
    size_t best = 0;
    double bestD = 1e300;
    for (size_t i = 0; i + 1 < b->p.size(); i += 2)
      if (const double d = std::hypot(b->p[i] - g[0], b->p[i + 1] - g[2]); d < bestD) {
        bestD = d;
        best = i / 2;
      }
    if (!moveCorner(ed, best, g[0], g[2])) shell_.say(shell_.phrase("ed.bldg.cornerNot"));
  } else if (which == "door" || which == "balcony" || which == "shop") {
    // (B1: on the selected building's wall nearest the tap – once)
    tool.clear();
    if (!(which == "door" ? placeDoor(ed, g[0], g[2]) : which == "shop" ? placeShop(ed, g[0], g[2]) : placeBalcony(ed, g[0], g[2]))) shell_.refresh();
  } else if (which == "wall") {
    // (B2, 2.4.0: the wall of the selected building nearest the tap into the wall view – once)
    tool.clear();
    const long w = wallAt(ed, g[0], g[2]);
    if (w >= 0) wall = w;
    shell_.refresh();
  } else if (which == "house") {
    // (B1: a corner of the new house – at the right angle to the last side where it is near it)
    const std::array<double, 2> c = snapCorner(house, g[0], g[2]);
    if (house.size() >= 2 && std::hypot(c[0] - house[house.size() - 2], c[1] - house.back()) < 0.5) return;
    house.insert(house.end(), {c[0], c[1]});
    drawHouse();
    shell_.refresh();
  }
}

void ThingsUi::drawHouse() {
  if (!houseTrace_) {
    houseTrace_ = el("div", "ed-trace ed-house-trace");
    houseTrace_.dataset("tool", "house");
  }
  if (!houseTrace_.parentElement()) shell_.root.append(houseTrace_);
  houseTrace_.replaceChildren();
  houseTrace_.hidden(house.empty());
  if (house.empty()) return;
  const dom::Rect u = shell_.hostOf().ui.getBoundingClientRect();
  const size_t n = house.size() / 2;
  const auto at = [&](size_t i, double& cx, double& cy) {
    const double x = house[i * 2], z = house[i * 2 + 1];
    const double y = shell_.hostOf().heightAt(x, z);
    return project(x, y == y ? y : shell_.view.y, z, cx, cy);
  };
  // the sides as dots (the last one back to the first, once there are three corners), the corners as marks
  for (size_t i = 0; i < n; i++) {
    if (i + 1 == n && n < 3) break;
    double ax = 0, ay = 0, bx = 0, by = 0;
    if (!at(i, ax, ay) || !at((i + 1) % n, bx, by)) continue;
    const int dots = std::clamp(static_cast<int>(std::hypot(bx - ax, by - ay) / 8), 1, 80);
    for (int k = 1; k < dots; k++) {
      const dom::El dot = el("div", "ed-trace-dot");
      dot.style("left", jsStr(ax + (bx - ax) * k / dots - u.left) + "px");
      dot.style("top", jsStr(ay + (by - ay) * k / dots - u.top) + "px");
      houseTrace_.append(dot);
    }
  }
  for (size_t i = 0; i < n; i++) {
    double cx = 0, cy = 0;
    if (!at(i, cx, cy)) continue;
    const dom::El m = el("div", "ed-mark ed-house-corner");
    m.style("left", jsStr(cx - u.left) + "px");
    m.style("top", jsStr(cy - u.top) + "px");
    houseTrace_.append(m);
  }
}

void ThingsUi::frame(Camera&) {
  const Editor& ed = *shell_.editor();
  // (B1: the new house's outline follows the view)
  if (tool == "house" && !house.empty()) drawHouse();
  const size_t n = std::min<size_t>(ed.others.size(), 80);
  while (marks_.size() < n) {
    const dom::El m = el("div", "ed-mark ed-mark-more");
    shell_.root.append(m);
    marks_.push_back(m);
  }
  const dom::Rect u = shell_.hostOf().ui.getBoundingClientRect();
  for (size_t i = 0; i < marks_.size(); i++) {
    double cx = 0, cy = 0;
    const bool on = i < n && project(ed.others[i].x, ed.others[i].y, ed.others[i].z, cx, cy);
    marks_[i].hidden(!on);
    if (!on) continue;
    marks_[i].style("left", jsStr(cx - u.left) + "px");
    marks_[i].style("top", jsStr(cy - u.top) + "px");
  }
}

}  // namespace fs::ed
