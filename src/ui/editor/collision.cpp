// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/collision.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "core/js.h"
#include "editor/schema.h"
#include "editor/tools/collision.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

const double COLL_PI = 3.14159265358979323846;

std::string metres(double v) { return jsNumberText(std::round(v * 100) / 100) + " m"; }

/** the step of a size: a quarter metre, half a metre from a metre on */
double sizeStep(double v) { return v >= 1 ? 0.5 : 0.25; }

}  // namespace

CollisionUi::CollisionUi(CollisionHost h) : host(std::move(h)) {}

bool CollisionUi::shown() const { return host.editor && host.editor->layerShown("collision"); }

void CollisionUi::cancel() {
  tool.clear();
  again();
}

std::vector<ShellOutline> CollisionUi::outlines() const {
  std::vector<ShellOutline> out;
  if (!shown() || !host.center) return out;
  const Editor& ed = *host.editor;
  const std::array<double, 2> c = host.center();
  // (asked every picture: made anew when the view went some metres, the steps or the patches or the tiles changed)
  const PickWorld w = ed.world();
  const std::string key = std::to_string(std::lround(c[0] / 4)) + "," + std::to_string(std::lround(c[1] / 4)) + "," + std::to_string(w.patches ? w.patches->version : 0) + "," +
                          std::to_string(ed.session.cursor) + "," + std::to_string(ed.session.steps.size()) + "," + std::to_string(w.tiles ? w.tiles->tiles.size() : 0) + "," +
                          (ed.selected ? ed.selected->ref.p + ":" + std::to_string(ed.selected->x) : std::string()) +
                          // (2.6 lane x: a corner in hand – the shape as it would be, every picture)
                          (corner >= 0 ? ":pull" + std::to_string(corner) + ":" + std::to_string(pulled.x) + ":" + std::to_string(pulled.z) + ":" + std::to_string(pulled.w) + ":" + std::to_string(pulled.l) : std::string());
  if (key == drawnFor_) return drawn_;
  // (what is selected is drawn as the one in hand)
  std::vector<double> selected;
  if (ed.selected && ed.selected->kind == "collider") {
    patch::CollShape s;
    patch::shapeFrom(ed.selected->record, s);
    selected = shapeOutline(s);
  }
  for (CollDraw& d : collisionNear(ed.world(), c[0], c[1], 90, 500)) {
    ShellOutline o;
    o.closed = d.closed;
    o.cls = std::string("coll") + (d.off ? " off" : "") + (d.own ? " own" : "");
    o.active = d.own && !selected.empty() && d.xz.size() == selected.size() && std::equal(d.xz.begin(), d.xz.end(), selected.begin(), [](double a, double b) { return std::abs(a - b) < 0.01; });
    o.xz = std::move(d.xz);
    // (2.6 lane x: the box in hand shows its corners – they can be pulled)
    if (o.active && o.xz.size() == 8) o.corners = true;
    out.push_back(std::move(o));
  }
  // (2.6 lane x: while a corner is pulled, the shape as it would be – the corner in hand drawn larger)
  if (corner >= 0) {
    ShellOutline o;
    o.cls = "coll own pull";
    o.active = true;
    o.dashed = true;
    o.xz = shapeOutline(pulled);
    if (!pulled.cyl) {
      o.corners = true;
      o.mark = corner;
    }
    out.push_back(std::move(o));
  }
  drawnFor_ = key;
  drawn_ = out;
  return out;
}

bool CollisionUi::tapped(double x, double, double z) {
  Editor& ed = *host.editor;
  if (tool == "place") {
    tool.clear();
    patch::CollShape s;
    s.x = x;
    s.z = z;
    s.y = JS_NAN;
    s.cyl = placeCyl;
    s.w = placeCyl ? 0.3 : 0.4;
    s.l = placeCyl ? 0.3 : 3;
    s.h = 1.2;
    if (!addShape(ed, s)) again();
    return true;
  }
  if (tool == "move") {
    tool.clear();
    if (!ed.selected || ed.selected->kind != "collider" || !changeShape(ed, *ed.selected, [&] {
          Json v = Json::makeObject();
          v.set("x", Json(std::round(x * 100) / 100));
          v.set("z", Json(std::round(z * 100) / 100));
          return v;
        }()))
      again();
    return true;
  }
  if (!shown()) return false;
  // a box, a post or a wall of the layer – things and buildings are the shell's to pick
  const std::optional<Thing> hit = collisionAt(ed.world(), x, z, host.reach ? host.reach() : 1.0);
  if (!hit) return false;
  ed.others.clear();
  ed.select(*hit);
  return true;
}

void CollisionUi::toolBar(const dom::El& into) {
  if (tool.empty()) return;
  into.append(el("span", "ed-tool-words", t(tool == "move" ? "ed.coll.hintMove" : placeCyl ? "ed.coll.hintPost" : "ed.coll.hintBox")));
  const dom::El cancelBtn = iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancel(); });
  cancelBtn.dataset("act", "collCancel");
  into.append(cancelBtn);
}

dom::El CollisionUi::stepper(const std::string& label, const std::string& value, const std::string& key, std::function<void(int)> by) const {
  const dom::El row = el("div", "ed-row");
  row.dataset("key", key);
  const dom::El ctl = el("div", "ed-ctl");
  ctl.append(iconButton("ed-step", "", "−", t("ed.coll.smaller"), [by] { by(-1); }), el("output", "", value), iconButton("ed-step", "", "+", t("ed.coll.larger"), [by] { by(1); }));
  row.append(el("label", "", label), ctl);
  return row;
}

// --- 2.6 lane x (lane s's leftovers): typed sizes, pulled corners ---

dom::El CollisionUi::typedStepper(const std::string& label, double value, const std::string& key, double lo, double hi, std::function<void(int)> by, std::function<void(double)> typed) const {
  const dom::El row = el("div", "ed-row");
  row.dataset("key", key);
  const dom::El ctl = el("div", "ed-ctl");
  const dom::El field = el("input", "ed-text ed-num");
  field.type("number");
  field.setAttribute("inputmode", "decimal");
  field.setAttribute("step", "0.01");
  field.setAttribute("min", jsNumberText(lo));
  field.setAttribute("max", jsNumberText(hi));
  field.setAttribute("aria-label", label);
  field.value(jsNumberText(std::round(value * 100) / 100));
  field.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  field.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  field.on("change", [field, lo, hi, value, typed](dom::Event&) {
    // (a comma as the decimal sign is as good as a point; what is no number leaves the size as it is)
    std::string text = field.value();
    std::replace(text.begin(), text.end(), ',', '.');
    char* end = nullptr;
    const double v = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || !(v == v)) {
      field.value(jsNumberText(std::round(value * 100) / 100));
      return;
    }
    const double to = std::round(std::clamp(v, lo, hi) * 100) / 100;
    if (std::abs(to - value) < 0.005) field.value(jsNumberText(to));
    else typed(to);
  });
  ctl.append(iconButton("ed-step", "", "−", t("ed.coll.smaller"), [by] { by(-1); }), field, el("span", "ed-unit", "m"), iconButton("ed-step", "", "+", t("ed.coll.larger"), [by] { by(1); }));
  row.append(el("label", "", label), ctl);
  return row;
}

patch::CollShape CollisionUi::pullCorner(const patch::CollShape& s, int c, double x, double z) {
  patch::CollShape out = s;
  if (s.cyl || c == 4) {
    out.w = std::round(std::clamp(2 * std::hypot(x - s.x, z - s.z), 0.1, 100.0) * 100) / 100;
    return out;
  }
  // (the box's own axes – editor/tools/collision.cpp boxCorners: forwards along its length, right along its width;
  //  its corners in the order +f+r, +f−r, −f−r, −f+r)
  const double fx = -std::sin(s.yaw), fz = -std::cos(s.yaw);
  const double rx = -fz, rz = fx;
  const double sf = c == 0 || c == 1 ? 1 : -1, sr = c == 0 || c == 3 ? 1 : -1;
  // the corner across stays
  const double ox = s.x - sf * fx * s.l / 2 - sr * rx * s.w / 2, oz = s.z - sf * fz * s.l / 2 - sr * rz * s.w / 2;
  const double a = (x - ox) * fx + (z - oz) * fz, b = (x - ox) * rx + (z - oz) * rz;
  out.l = std::round(std::clamp(std::abs(a), 0.1, 100.0) * 100) / 100;
  out.w = std::round(std::clamp(std::abs(b), 0.1, 100.0) * 100) / 100;
  const double da = (a < 0 ? -1 : 1) * out.l / 2, db = (b < 0 ? -1 : 1) * out.w / 2;
  out.x = std::round((ox + fx * da + rx * db) * 100) / 100;
  out.z = std::round((oz + fz * da + rz * db) * 100) / 100;
  return out;
}

bool CollisionUi::dragged(int phase, double x, double, double z) {
  Editor& ed = *host.editor;
  if (phase == 0) {
    corner = -1;
    if (!shown() || !tool.empty() || !ed.selected || ed.selected->kind != "collider") return false;
    patch::CollShape s;
    patch::shapeFrom(ed.selected->record, s);
    const double reach = std::max(0.5, host.reach ? host.reach() * 1.3 : 1.0);
    if (s.cyl) {
      if (std::abs(std::hypot(x - s.x, z - s.z) - s.w / 2) > reach) return false;
      corner = 4;
    } else {
      const std::vector<double> c = shapeOutline(s);
      double best = reach;
      for (int i = 0; i < 4; i++) {
        const double d = std::hypot(x - c[static_cast<size_t>(i) * 2], z - c[static_cast<size_t>(i) * 2 + 1]);
        if (d <= best) {
          best = d;
          corner = i;
        }
      }
      if (corner < 0) return false;
    }
    pulled = s;
    return true;
  }
  if (corner < 0) return false;
  if (phase == 3 || !ed.selected || ed.selected->kind != "collider") {
    corner = -1;
    again();
    return true;
  }
  patch::CollShape s;
  patch::shapeFrom(ed.selected->record, s);
  pulled = pullCorner(s, corner, x, z);
  if (phase == 1) return true;
  // lifted: one step (nothing, if it is as it was)
  corner = -1;
  Json v = Json::makeObject();
  if (std::abs(pulled.w - s.w) >= 0.005) v.set("w", Json(pulled.w));
  if (!s.cyl) {
    if (std::abs(pulled.l - s.l) >= 0.005) v.set("l", Json(pulled.l));
    if (std::abs(pulled.x - s.x) >= 0.005 || std::abs(pulled.z - s.z) >= 0.005) {
      v.set("x", Json(pulled.x));
      v.set("z", Json(pulled.z));
    }
  }
  if (v.object.empty() || !changeShape(ed, *ed.selected, v)) again();
  return true;
}

// --- 2.6 lane x: end ---

void CollisionUi::inspector(const dom::El& into, const Thing& thing) {
  Editor& ed = *host.editor;
  if (thing.kind == "wall") {
    const bool on = hasCollision(ed.world(), thing);
    into.append(el("p", "ed-muted", t("ed.coll.wall", {{"n", jsNumberText(std::round(thing.record.at("len").asNum() * 10) / 10)}})));
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "col");
    row.append(el("label", "", t("ed.coll.title")));
    row.append(iconButton(std::string("ed-choice ed-tick") + (on ? " on" : ""), on ? "tickOn" : "tickOff", "", t("ed.coll.title"), [this, thing, on] { setCollision(*host.editor, {thing}, !on); }));
    into.append(row);
    return;
  }
  if (thing.kind != "collider") return;
  patch::CollShape s;
  patch::shapeFrom(thing.record, s);
  // what it is for
  {
    const Json& of = thing.record.at("of");
    const std::string kind = of.isObject() ? (of.at("k").asStr() == "object" && !of.at("code").asStr().empty() ? "object:" + of.at("code").asStr() : of.at("k").asStr()) : "";
    into.append(el("p", "ed-muted ed-coll-of", kind.empty() ? t("ed.coll.alone") : t("ed.coll.of", {{"what", t(kindLabel(kind))}})));
  }
  // box or post
  {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "shape");
    row.append(el("label", "", t("ed.coll.shape")));
    const dom::El set = el("div", "ed-choices");
    for (const bool cyl : {false, true}) {
      const dom::El b = iconButton(std::string("ed-choice") + (s.cyl == cyl ? " on" : ""), cyl ? "cylinder" : "collision", t(cyl ? "ed.coll.post" : "ed.coll.box"), "", [this, thing, cyl] {
        Json v = Json::makeObject();
        v.set("shape", Json(cyl ? "cyl" : "box"));
        changeShape(*host.editor, thing, v);
      });
      b.dataset("shape", cyl ? "cyl" : "box");
      set.append(b);
    }
    row.append(set);
    into.append(row);
  }
  const auto size = [&](const char* key, const char* label, double now, double lo, double hi) {
    // (2.6 lane x: the number can be typed – to the centimetre – as well as stepped)
    into.append(typedStepper(t(label), now, key, lo, hi,
                             [this, thing, key, now, lo, hi](int by) {
                               Json v = Json::makeObject();
                               v.set(key, Json(std::clamp(now + by * sizeStep(by < 0 ? now - 0.01 : now), lo, hi)));
                               changeShape(*host.editor, thing, v);
                             },
                             [this, thing, key](double to) {
                               Json v = Json::makeObject();
                               v.set(key, Json(to));
                               changeShape(*host.editor, thing, v);
                             }));
  };
  size("w", s.cyl ? "ed.coll.across" : "ed.coll.width", s.w, 0.1, 100);
  if (!s.cyl) size("l", "ed.coll.length", s.l, 0.1, 100);
  size("h", "ed.coll.height", s.h, 0.25, 50);
  // (2.6, lane s: its foot above the ground – what is lower than that passes under it; the collider honours both)
  size("up", "ed.s26.coll.up", s.up, 0, 60);
  if (!s.cyl) {
    const double deg = std::fmod(std::round(s.yaw * 180 / COLL_PI) + 720, 360);
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "yaw");
    row.append(el("label", "", t("ed.prop.facing")));
    const dom::El ctl = el("div", "ed-ctl");
    const auto turn = [this, thing, s](double by) {
      Json v = Json::makeObject();
      v.set("yaw", Json(std::round((s.yaw + by * COLL_PI / 180) * 10000) / 10000));
      changeShape(*host.editor, thing, v);
    };
    ctl.append(iconButton("ed-step", "", "⟲", t("ed.coll.turnLeft"), [turn] { turn(15); }), el("output", "", jsNumberText(deg) + "°"), iconButton("ed-step", "", "⟳", t("ed.coll.turnRight"), [turn] { turn(-15); }));
    row.append(ctl);
    into.append(row);
  }
  const dom::El acts = el("div", "ed-actions");
  const dom::El move = iconButton(std::string("ed-wide") + (tool == "move" ? " on" : ""), "move", t("ed.move"), t("ed.coll.hintMove"), [this] {
    tool = tool == "move" ? std::string() : std::string("move");
    again();
  });
  move.dataset("act", "collMove");
  const dom::El del = iconButton("ed-wide ed-danger", "delete", t("ed.delete"), "", [this, thing] {
    tool.clear();
    removeShape(*host.editor, thing);
  });
  del.dataset("act", "collDelete");
  acts.append(move);
  // (2.6, lane s: a thing may have several shapes – another one beside this, to be sized and moved)
  if (thing.record.at("of").isObject()) {
    const dom::El another = iconButton("ed-wide", "collision", t("ed.s26.coll.more"), "", [this, thing] {
      tool.clear();
      addShapeBeside(*host.editor, thing);
    });
    another.dataset("act", "collMore");
    acts.append(another);
  }
  acts.append(del);
  into.append(acts);
  (void)ed;
}

void CollisionUi::extra(const dom::El& into, const Thing& thing) {
  if (!switchable(thing) || thing.kind == "wall") return;
  Editor& ed = *host.editor;
  const bool on = hasCollision(ed.world(), thing);
  const dom::El box = el("div", "ed-coll");
  const dom::El row = el("div", "ed-row");
  row.dataset("key", "col");
  row.append(el("label", "", t("ed.coll.title")));
  const dom::El sw = iconButton(std::string("ed-choice ed-tick") + (on ? " on" : ""), on ? "tickOn" : "tickOff", t(on ? "ed.coll.on" : "ed.coll.off"), t("ed.coll.title"), [this, thing, on] { setCollision(*host.editor, {thing}, !on); });
  sw.dataset("act", "collSwitch");
  row.append(sw);
  box.append(row);
  // (2.6, lane s – the user's request 12, "do not see how to change collision box": what it collides with is said
  //  here, in every thing's sheet, with a picture of the shape – whether the Collision layer is on or not – and
  //  "Edit collision" puts that shape in hand: the layer on, the shape selected, its sizes below)
  const ThingCollision is = collisionOf(ed.world(), thing);
  for (const patch::CollShape& s : is.shapes) {
    const dom::El shape = el("p", "ed-muted ed-coll-is");
    shape.dataset("shape", s.cyl ? "cyl" : "box");
    shape.append(icon(s.cyl ? "cylinder" : "collision"));
    const std::string size = s.cyl ? "⌀ " + jsNumberText(std::round(s.w * 100) / 100) + " × " + metres(s.h) : jsNumberText(std::round(s.l * 100) / 100) + " × " + jsNumberText(std::round(s.w * 100) / 100) + " × " + metres(s.h);
    shape.append(el("span", "", t(s.cyl ? "ed.coll.post" : "ed.coll.box") + " · " + size + (s.up >= 0.005 ? " · ↑ " + metres(s.up) : "")));
    box.append(shape);
  }
  const dom::El edit = iconButton("ed-wide ed-coll-edit", "collision", t("ed.s26.coll.edit"), "", [this, thing] { editCollision(*host.editor, thing); });
  edit.dataset("act", "collEdit");
  box.append(edit);
  into.append(box);
}

void CollisionUi::many(const dom::El& into, const std::vector<Thing>& things) {
  size_t can = 0, on = 0;
  const PickWorld w = host.editor->world();
  for (const Thing& th : things)
    if (switchable(th)) {
      can++;
      on += hasCollision(w, th) ? 1 : 0;
    }
  if (!can) return;
  const dom::El row = el("div", "ed-row ed-coll");
  row.dataset("key", "col");
  row.append(el("label", "", t("ed.coll.title") + (on == can ? "" : on == 0 ? " · " + t("ed.coll.off") : " · " + t("ed.mixed"))));
  const dom::El set = el("div", "ed-choices");
  const dom::El allOn = iconButton(std::string("ed-choice") + (on == can ? " on" : ""), "tickOn", t("ed.coll.allOn"), "", [this, things] { setCollision(*host.editor, things, true); });
  allOn.dataset("act", "collAllOn");
  const dom::El allOff = iconButton(std::string("ed-choice") + (on == 0 ? " on" : ""), "tickOff", t("ed.coll.allOff"), "", [this, things] { setCollision(*host.editor, things, false); });
  allOff.dataset("act", "collAllOff");
  set.append(allOn, allOff);
  row.append(set);
  into.append(row);
}

void CollisionUi::addTiles(const dom::El& grid, const std::function<void()>& close) {
  for (const bool cyl : {false, true}) {
    const dom::El b = iconButton("ed-kind", cyl ? "cylinder" : "collision", t(cyl ? "ed.coll.addPost" : "ed.coll.addBox"), "", [this, cyl, close] {
      if (close) close();
      placeCyl = cyl;
      tool = "place";
      // (what is put there cannot be seen but on this layer)
      if (!host.editor->layerShown("collision")) host.editor->showLayer("collision", true);
      again();
    });
    b.dataset("kind", cyl ? "collider:cyl" : "collider:box");
    grid.append(b);
  }
}

}  // namespace fs::ed
