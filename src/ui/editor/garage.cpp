// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/garage.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "editor/tools/openable.h"
#include "platform/json.h"
#include "ui/editor/icons.h"
#include "world/assets.h"

namespace fs::ed {

namespace {

using dom::el;

const double PI = 3.14159265358979323846;

std::string metres(double v) { return jsNumberText(std::round(v * 100) / 100) + " m"; }

/** the colours offered for walls, doors and roofs */
const std::vector<std::string>& wallColours() {
  static const std::vector<std::string> c = {"#d8d2c4", "#e8e4da", "#c0bcb2", "#b9856a", "#8f9498", "#6f7f6a"};
  return c;
}
const std::vector<std::string>& doorColours() {
  static const std::vector<std::string> c = {"#7d848c", "#f1f1ee", "#3d4146", "#7a4a2c", "#2f5d3a", "#8a2a25", "#2c4a70"};
  return c;
}
const std::vector<std::string>& roofColours() {
  static const std::vector<std::string> c = {"#4b4c50", "#7c7d7a", "#8a4a38", "#3a3f36"};
  return c;
}

/** the pictures of the library a wall or a door can take (colour pictures, not their maps) */
std::vector<patch::AssetMeta> pictures() {
  std::vector<patch::AssetMeta> out;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.kind == "texture" && m.role.empty()) out.push_back(m);
  return out;
}

}  // namespace

GarageUi::GarageUi(GarageHost h) : host(std::move(h)) {}

void GarageUi::cancel() {
  if (tool.empty()) return;
  tool.clear();
  again();
}

void GarageUi::addTiles(const dom::El& grid, const std::function<void()>& close) {
  const dom::El garage = iconButton("ed-kind", "kindBuilding", t("ed.g26.add"), "", [this, close] {
    if (close) close();
    tool = "place";
    again();
  });
  garage.dataset("kind", "garage");
  grid.append(garage);
  const dom::El door = iconButton("ed-kind", "kindBuilding", t("ed.g26.addDoor"), "", [this, close] {
    if (close) close();
    tool = "door";
    again();
  });
  door.dataset("kind", "garage:door");
  grid.append(door);
}

void GarageUi::toolBar(const dom::El& into) {
  if (tool.empty() || !host.editor) return;
  const GarageChoice c = garageChoice(*host.editor);
  into.append(el("span", "ed-tool-words", t(tool == "door" ? "ed.g26.hintDoor" : "ed.g26.hintPlace")));
  // open or shut when the game starts: asked before it stands
  const dom::El open = iconButton(std::string("ed-choice ed-check") + (c.open ? " on" : ""), c.open ? "tickOn" : "tickOff", t("ed.g26.open"), "", [this] {
    GarageChoice now = garageChoice(*host.editor);
    now.open = !now.open;
    setGarageChoice(*host.editor, now);
    again();
  });
  open.dataset("act", "garageOpen");
  open.setAttribute("aria-pressed", c.open ? "true" : "false");
  into.append(open);
  if (tool == "place") {
    const dom::El turn = iconButton("ed-choice", "rotate", jsNumberText(c.turn) + "°", t("ed.prop.facing"), [this] {
      GarageChoice now = garageChoice(*host.editor);
      now.turn = std::fmod(now.turn + 45, 360);
      setGarageChoice(*host.editor, now);
      again();
    });
    turn.dataset("act", "garageTurn");
    into.append(turn);
  }
  const dom::El more = iconButton("ed-choice", "more", t("ed.g26.more"), "", [this] {
    if (host.openPanel) host.openPanel("garage");
  });
  more.dataset("act", "garageMore");
  into.append(more);
  const dom::El cancelBtn = iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancel(); });
  cancelBtn.dataset("act", "garageCancel");
  into.append(cancelBtn);
}

bool GarageUi::tapped(double x, double, double z) {
  if (tool != "place" || !host.editor) return false;
  Editor& ed = *host.editor;
  const GarageChoice c = garageChoice(ed);
  tool.clear();
  if (!placeGarage(ed, c.spec, c.open, x, z, c.turn * PI / 180)) {
    if (host.say) host.say(t("ed.g26.notPlaced"));
    again();
  } else if (host.say) {
    host.say(t(c.open ? "ed.g26.placedOpen" : "ed.g26.placedShut"));
  }
  return true;
}

bool GarageUi::rayTapped(const Vector3& origin, const Vector3& dir) {
  if (tool != "door" || !host.editor) return false;
  Editor& ed = *host.editor;
  const GarageChoice c = garageChoice(ed);
  tool.clear();
  const std::optional<WallHit> hit = pickWall(origin, dir, ed.world());
  if (!hit || !placeGarageDoor(ed, c.spec, c.open, *hit)) {
    if (host.say) host.say(t("ed.g26.noWall"));
    again();
  }
  return true;
}

void GarageUi::choices(const dom::El& into, const patch::GarageSpec& g, bool open, const std::function<void(const patch::GarageSpec&, bool)>& put) const {
  const auto row = [&](const char* key, const std::string& label) {
    const dom::El r = el("div", "ed-row");
    r.dataset("key", key);
    r.append(el("label", "", label));
    return r;
  };
  // open or shut when the game starts
  {
    const dom::El b = iconButton(std::string("ed-wide ed-check") + (open ? " on" : ""), open ? "tickOn" : "tickOff", t("ed.g26.open"), "", [g, open, put] { put(g, !open); });
    b.dataset("act", "open");
    b.setAttribute("aria-pressed", open ? "true" : "false");
    into.append(b);
    into.append(el("small", "ed-muted", t("ed.g26.openHint")));
  }
  const auto stepper = [&](const char* key, const std::string& label, const std::string& value, std::function<void(patch::GarageSpec&, int)> change) {
    const dom::El r = row(key, label);
    const dom::El ctl = el("div", "ed-ctl");
    const auto by = [g, open, put, change](int d) {
      patch::GarageSpec next = g;
      change(next, d);
      put(patch::garageFrom(patch::garageText(next)), open);
    };
    const dom::El less = iconButton("ed-step", "", "−", label + " −", [by] { by(-1); });
    less.dataset("step", "-");
    const dom::El more = iconButton("ed-step", "", "+", label + " +", [by] { by(1); });
    more.dataset("step", "+");
    ctl.append(less, el("output", "", value), more);
    r.append(ctl);
    into.append(r);
  };
  const auto oneOf = [&](const char* key, const std::string& label, const std::vector<std::string>& kinds, const std::string& now, const char* texts, std::function<void(patch::GarageSpec&, const std::string&)> change) {
    const dom::El r = row(key, label);
    const dom::El set = el("div", "ed-choices");
    for (const std::string& k : kinds) {
      const dom::El b = iconButton(std::string("ed-choice") + (k == now ? " on" : ""), "", t(std::string(texts) + k), "", [g, open, put, change, k] {
        patch::GarageSpec next = g;
        change(next, k);
        put(next, open);
      });
      b.dataset("value", k);
      set.append(b);
    }
    r.append(set);
    into.append(r);
  };
  if (g.body) stepper("n", t("ed.g26.bays"), g.n == 1 ? t("ed.g26.single") : g.n == 2 ? t("ed.g26.double") : t("ed.g26.row", {{"n", static_cast<double>(g.n)}}), [](patch::GarageSpec& s, int d) { s.n += d; });
  oneOf("door", t("ed.g26.door"), patch::garageDoorKinds(), g.door, "ed.g26.door.", [](patch::GarageSpec& s, const std::string& k) { s.door = k; });
  if (g.body) oneOf("roof", t("ed.g26.roof"), patch::garageRoofKinds(), g.roof, "ed.g26.roof.", [](patch::GarageSpec& s, const std::string& k) { s.roof = k; });
  if (g.body) {
    stepper("w", t("ed.g26.bayWidth"), metres(g.w), [](patch::GarageSpec& s, int d) { s.w += 0.25 * d; });
    stepper("d", t("ed.g26.depth"), metres(g.d), [](patch::GarageSpec& s, int d) { s.d += 0.5 * d; });
    stepper("h", t("ed.g26.height"), metres(g.h), [](patch::GarageSpec& s, int d) { s.h += 0.1 * d; });
  }
  stepper("dw", t("ed.g26.doorWidth"), metres(g.dw), [](patch::GarageSpec& s, int d) { s.dw += 0.1 * d; });
  stepper("dh", t("ed.g26.doorHeight"), metres(g.dh), [](patch::GarageSpec& s, int d) { s.dh += 0.1 * d; });
  const auto swatches = [&](const char* key, const std::string& label, const std::vector<std::string>& colours, const std::string& now, std::function<void(patch::GarageSpec&, const std::string&)> change) {
    const dom::El r = row(key, label);
    const dom::El set = el("div", "ed-choices");
    for (const std::string& hex : colours) {
      const dom::El b = iconButton(std::string("ed-choice ed-swatch") + (hex == now ? " on" : ""), "", "", hex, [g, open, put, change, hex] {
        patch::GarageSpec next = g;
        change(next, hex);
        put(next, open);
      });
      b.style("background", hex);
      b.dataset("value", hex);
      set.append(b);
    }
    r.append(set);
    into.append(r);
  };
  if (g.body) swatches("wc", t("ed.g26.wallColour"), wallColours(), g.wc, [](patch::GarageSpec& s, const std::string& c) { s.wc = c; });
  swatches("dc", t("ed.g26.doorColour"), doorColours(), g.dc, [](patch::GarageSpec& s, const std::string& c) { s.dc = c; });
  if (g.body) swatches("rc", t("ed.g26.roofColour"), roofColours(), g.rc, [](patch::GarageSpec& s, const std::string& c) { s.rc = c; });
  // a picture of the library on the walls / on the doors: none, then each in turn
  const std::vector<patch::AssetMeta> lib = pictures();
  const auto picture = [&](const char* key, const std::string& label, const std::string& now, std::function<void(patch::GarageSpec&, const std::string&)> change) {
    const dom::El r = row(key, label);
    const dom::El ctl = el("div", "ed-ctl");
    long at = -1;
    for (size_t i = 0; i < lib.size(); i++)
      if (lib[i].id == now) at = static_cast<long>(i);
    const std::string name = now.empty() ? t("ed.g26.noPicture") : at >= 0 ? lib[static_cast<size_t>(at)].name : now;
    const auto by = [g, open, put, change, lib, at](int d) {
      // (… none, the first, the second, … none)
      const long n = static_cast<long>(lib.size()) + 1;
      const long next = ((at + 1 + d) % n + n) % n;
      patch::GarageSpec s = g;
      change(s, next == 0 ? std::string() : lib[static_cast<size_t>(next - 1)].id);
      put(s, open);
    };
    const dom::El less = iconButton("ed-step", "left", "", label + " −", [by] { by(-1); });
    less.dataset("step", "-");
    const dom::El more = iconButton("ed-step", "right", "", label + " +", [by] { by(1); });
    more.dataset("step", "+");
    ctl.append(less, el("output", "", name), more);
    r.append(ctl);
    into.append(r);
  };
  // (none in the library: nothing to choose from – "Assets" imports them)
  if (!lib.empty()) {
    if (g.body) picture("wt", t("ed.g26.wallPicture"), g.wt, [](patch::GarageSpec& s, const std::string& a) { s.wt = a; });
    picture("dt", t("ed.g26.doorPicture"), g.dt, [](patch::GarageSpec& s, const std::string& a) { s.dt = a; });
  }
  if (g.body) {
    const dom::El lamp = iconButton(std::string("ed-wide ed-check") + (g.lamp ? " on" : ""), g.lamp ? "tickOn" : "tickOff", t("ed.g26.lamp"), "", [g, open, put] {
      patch::GarageSpec next = g;
      next.lamp = !next.lamp;
      put(next, open);
    });
    lamp.dataset("act", "lamp");
    into.append(lamp);
  }
}

void GarageUi::panel(const dom::El& into) {
  if (!host.editor) return;
  const GarageChoice c = garageChoice(*host.editor);
  into.append(el("h3", "", t("ed.g26.title")));
  into.append(el("p", "ed-muted", t("ed.g26.panelHint")));
  const dom::El box = el("div", "ed-garage");
  box.dataset("box", "garage");
  choices(box, c.spec, c.open, [this](const patch::GarageSpec& g, bool open) {
    GarageChoice now = garageChoice(*host.editor);
    now.spec = g;
    now.open = open;
    setGarageChoice(*host.editor, now);
    again();
  });
  into.append(box);
  const dom::El go = iconButton("ed-wide", "check", t("ed.g26.place"), "", [this] {
    tool = "place";
    if (host.openPanel) host.openPanel("");
    again();
  });
  go.dataset("act", "garagePlace");
  into.append(go);
}

void GarageUi::opens(const dom::El& into, const Thing& thing) {
  const std::optional<ObjectOpens> op = opensOf(thing);
  const dom::El box = el("div", "ed-box ed-opens");
  box.dataset("box", "opens");
  box.append(el("h4", "", t("ed.g26.opens.title")));
  const std::string way = op ? openWay(*op) : std::string();
  const dom::El set = el("div", "ed-choices");
  set.dataset("key", "op");
  {
    const dom::El none = iconButton(std::string("ed-choice") + (!op ? " on" : ""), "", t("ed.g26.opens.no"), "", [this] {
      if (!setOpens(*host.editor, std::nullopt)) again();
    });
    none.dataset("value", "none");
    set.append(none);
  }
  for (const std::string& w : openWays()) {
    const dom::El b = iconButton(std::string("ed-choice") + (way == w ? " on" : ""), "", t("ed.g26.opens." + w), "", [this, thing, w, op] {
      ObjectOpens next = openPreset(thing, w);
      if (op) next.open = op->open;
      if (!setOpens(*host.editor, next)) again();
    });
    b.dataset("value", w);
    set.append(b);
  }
  box.append(set);
  if (!op) {
    into.append(box);
    return;
  }
  const auto stepper = [&](const char* key, const std::string& label, const std::string& value, std::function<void(ObjectOpens&, int)> change) {
    const dom::El r = el("div", "ed-row");
    r.dataset("key", key);
    r.append(el("label", "", label));
    const dom::El ctl = el("div", "ed-ctl");
    const ObjectOpens now = *op;
    const auto by = [this, now, change](int d) {
      ObjectOpens next = now;
      change(next, d);
      if (!setOpens(*host.editor, next)) again();
    };
    const dom::El less = iconButton("ed-step", "", "−", label + " −", [by] { by(-1); });
    less.dataset("step", "-");
    const dom::El more = iconButton("ed-step", "", "+", label + " +", [by] { by(1); });
    more.dataset("step", "+");
    ctl.append(less, el("output", "", value), more);
    r.append(ctl);
    box.append(r);
  };
  if (op->k == "swing") {
    stepper("by", t("ed.g26.opens.angle"), jsNumberText(std::round(op->by * 180 / PI)) + "°", [](ObjectOpens& o, int d) { o.by = std::clamp(std::round(o.by * 180 / PI / 5 + d) * 5, 5.0, 180.0) * PI / 180; });
  } else {
    stepper("by", t("ed.g26.opens.way"), metres(op->by), [](ObjectOpens& o, int d) { o.by = std::clamp(std::round(o.by * 10 + d) / 10, 0.1, 50.0); });
  }
  stepper("t", t("ed.g26.opens.time"), jsNumberText(std::round(op->t * 10) / 10) + " s", [](ObjectOpens& o, int d) { o.t = std::clamp(std::round(o.t * 2 + d) / 2, 0.5, 30.0); });
  const dom::El open = iconButton(std::string("ed-wide ed-check") + (op->open ? " on" : ""), op->open ? "tickOn" : "tickOff", t("ed.g26.opens.open"), "", [this, op] {
    ObjectOpens next = *op;
    next.open = !next.open;
    if (!setOpens(*host.editor, next)) again();
  });
  open.dataset("act", "opensOpen");
  open.setAttribute("aria-pressed", op->open ? "true" : "false");
  box.append(open);
  box.append(el("small", "ed-muted", t("ed.g26.opens.game")));
  into.append(box);
}

void GarageUi::extra(const dom::El& into, const Thing& thing) {
  if (!host.editor || !thing.editable() || thing.kind != "object") return;
  if (garageThing(thing)) {
    const dom::El box = el("div", "ed-box ed-garage");
    box.dataset("box", "garage");
    box.append(el("h4", "", t("ed.g26.title")));
    choices(box, garageOf(thing), garageOpen(thing), [this](const patch::GarageSpec& g, bool open) {
      if (!setGarage(*host.editor, g, open)) again();
    });
    into.append(box);
    return;
  }
  if (canOpen(thing)) opens(into, thing);
}

}  // namespace fs::ed
