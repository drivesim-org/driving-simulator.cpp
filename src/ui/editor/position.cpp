// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/position.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "core/js.h"
#include "editor/tools/assist.h"
#include "editor/tools/attach.h"
#include "editor/tools/group.h"
#include "editor/tools/object.h"
#include "render/assetmodels.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

std::string fixed(double v, int decimals) {
  const double f = std::pow(10.0, decimals);
  const double r = std::round(v * f) / f;
  return jsNumberText(r == 0 ? 0 : r);
}

/** what names a thing among the others (for "the thing selected before") */
std::string nameOf(const Thing& t) { return t.kind + "|" + t.ref.p + "|" + t.ref.tile + "|" + std::to_string(t.ref.n); }

bool placedKind3(const std::string& kind) { return kind == "sign" || kind == "object" || kind == "tree" || kind == "parked"; }

}  // namespace

double typedNumber(const std::string& text) {
  std::string s;
  for (const char c : text) {
    if (c == ',') s += '.';
    else if ((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+') s += c;
    else if (c == ' ' && s.empty()) continue;
    else if (!s.empty()) break;
  }
  if (s.empty()) return JS_NAN;
  char* end = nullptr;
  const double v = std::strtod(s.c_str(), &end);
  return end == s.c_str() ? JS_NAN : v;
}

PlaceUi::PlaceUi(PlaceHost h) : host(std::move(h)) {}

PlaceUi::~PlaceUi() { endGhost(); }

void PlaceUi::cancel() {
  tool.clear();
  again();
}

dom::El PlaceUi::numberRow(const std::string& key, const std::string& label, double value, double step, const std::string& unit, int decimals, std::function<void(double)> put) const {
  const dom::El row = el("div", "ed-row ed-pos-row");
  row.dataset("key", key);
  row.append(el("label", "", label));
  const dom::El ctl = el("div", "ed-ctl");
  const dom::El input = el("input", "ed-text ed-num");
  input.type("text");
  input.setAttribute("inputmode", "decimal");
  input.setAttribute("autocomplete", "off");
  input.setAttribute("aria-label", label);
  input.setAttribute("maxlength", "12");
  input.value(fixed(value, decimals));
  input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  const std::function<void()> redraw = host.redraw;
  input.onchange([input, put, redraw] {
    const double v = typedNumber(input.value());
    if (v == v) put(v);
    // (what was typed is no number, or could not be: the value as it is)
    if (redraw) redraw();
  });
  const dom::El less = iconButton("ed-step", "", "−", label + " −", [put, value, step] { put(value - step); });
  less.dataset("step", "-");
  const dom::El more = iconButton("ed-step", "", "+", label + " +", [put, value, step] { put(value + step); });
  more.dataset("step", "+");
  ctl.append(less, input);
  if (!unit.empty()) ctl.append(el("span", "ed-unit", unit));
  ctl.append(more);
  row.append(ctl);
  return row;
}

void PlaceUi::extra(const dom::El& into, const Thing& thing) {
  if (!host.editor || !thing.editable() || !placedKind3(thing.kind)) return;
  Editor& ed = *host.editor;
  const TileObject o = objectOf(thing);
  const bool object = thing.kind == "object";
  const bool onWall = o.on && o.on->k == "wall";
  // the thing selected before this one: what "relative to: the previous thing" counts from
  {
    const std::string name = nameOf(thing);
    if (name != shown_) {
      if (!shown_.empty()) previous_ = shownAt_;
      shown_ = name;
      // (a thing just fixed to a wall is shown by the wall's measures; one that stands free, by the ground's)
      if (onWall) frame = PlaceFrame::Wall;
      else if (frame == PlaceFrame::Wall) frame = PlaceFrame::Ground;
    }
    shownAt_ = {o.x, o.dy.value_or(0), o.z};
  }
  PlaceFrame use = frame;
  if (use == PlaceFrame::Wall && !onWall) use = PlaceFrame::Ground;
  if (use == PlaceFrame::Previous && !previous_) use = PlaceFrame::Ground;
  const Place3d p = placeIn(ed, thing, use, previous_);
  const dom::El box = el("div", "ed-pos");
  box.dataset("box", "position");
  box.append(el("h4", "", t("ed.p26.pos.title")));
  // relative to
  {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "frame");
    row.append(el("label", "", t("ed.p26.pos.relative")));
    const dom::El set = el("div", "ed-choices");
    const auto choice = [&](PlaceFrame f, const char* id, const char* label, bool can) {
      if (!can) return;
      const dom::El b = iconButton(std::string("ed-choice") + (use == f ? " on" : ""), "", t(label), "", [this, f] {
        frame = f;
        again();
      });
      b.dataset("frame", id);
      set.append(b);
    };
    choice(PlaceFrame::Ground, "ground", "ed.p26.pos.ground", true);
    choice(PlaceFrame::Map, "map", "ed.p26.pos.map", true);
    choice(PlaceFrame::Wall, "wall", "ed.p26.pos.wall", onWall);
    choice(PlaceFrame::Previous, "previous", "ed.p26.pos.previous", previous_.has_value());
    row.append(set);
    box.append(row);
  }
  const std::optional<std::array<double, 3>> previous = previous_;
  const auto put = [this, use, previous](int part) {
    return [this, use, previous, part](double value) {
      if (!setPlaceValue(*host.editor, use, part, value, previous)) again();
    };
  };
  static const char* const AT_KEYS[3] = {"x", "h", "z"};
  const char* labels[3] = {"ed.p26.pos.x", "ed.p26.pos.height", "ed.p26.pos.z"};
  if (use == PlaceFrame::Wall) {
    labels[0] = "ed.p26.pos.along";
    labels[1] = "ed.p26.pos.up";
    labels[2] = "ed.p26.pos.off";
  } else if (use == PlaceFrame::Previous) {
    labels[0] = "ed.p26.pos.dx";
    labels[1] = "ed.p26.pos.dy";
    labels[2] = "ed.p26.pos.dz";
  } else if (use == PlaceFrame::Map) {
    labels[1] = "ed.p26.pos.heightMap";
  }
  for (int i = 0; i < 3; i++) {
    // (only an object has a height of its own: the others stand on the ground)
    if (i == 1 && !object) continue;
    box.append(numberRow(std::string("pos:") + AT_KEYS[i], t(labels[i]), p.at[static_cast<size_t>(i)], lenStep, "m", 2 + (lenStep < 0.1 ? 1 : 0), put(i)));
  }
  // the step of − / +
  {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "step");
    row.append(el("label", "", t("ed.p26.pos.step")));
    const dom::El set = el("div", "ed-choices");
    for (const double s : {0.01, 0.1, 1.0}) {
      const dom::El b = iconButton(std::string("ed-choice") + (std::abs(lenStep - s) < 1e-9 ? " on" : ""), "", s < 0.05 ? "1 cm" : s < 0.5 ? "10 cm" : "1 m", "", [this, s] {
        lenStep = s;
        again();
      });
      b.dataset("len", jsNumberText(s));
      set.append(b);
    }
    row.append(set);
    box.append(row);
  }
  if (object) {
    static const char* const TURN_KEYS[3] = {"yaw", "pitch", "roll"};
    static const char* const TURN_LABELS[3] = {"ed.p26.pos.yaw", "ed.p26.pos.pitch", "ed.p26.pos.roll"};
    for (int i = 0; i < 3; i++) box.append(numberRow(std::string("pos:") + TURN_KEYS[i], t(TURN_LABELS[i]), p.turn[static_cast<size_t>(i)], angStep, "°", 1, put(3 + i)));
    {
      const dom::El row = el("div", "ed-row");
      row.dataset("key", "angle");
      row.append(el("label", "", t("ed.p26.pos.angleStep")));
      const dom::El set = el("div", "ed-choices");
      for (const double s : {1.0, 15.0, 90.0}) {
        const dom::El b = iconButton(std::string("ed-choice") + (std::abs(angStep - s) < 1e-9 ? " on" : ""), "", jsNumberText(s) + "°", "", [this, s] {
          angStep = s;
          again();
        });
        b.dataset("ang", jsNumberText(s));
        set.append(b);
      }
      row.append(set);
      box.append(row);
    }
    static const char* const SIZE_KEYS[3] = {"sx", "sy", "sz"};
    static const char* const SIZE_LABELS[3] = {"ed.p26.pos.sizeX", "ed.p26.pos.sizeY", "ed.p26.pos.sizeZ"};
    for (int i = 0; i < 3; i++) {
      const double now = p.size[static_cast<size_t>(i)];
      box.append(numberRow(std::string("pos:") + SIZE_KEYS[i], t(SIZE_LABELS[i]), now, now >= 2 ? 0.5 : now > 0.2 ? 0.1 : 0.01, "×", 2, put(6 + i)));
    }
  }
  // copy / paste of a place
  {
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const dom::El copy = iconButton("ed-wide", "copy", t("ed.p26.pos.copy"), "", [this] {
      if (copyPlace(*host.editor) && host.say) host.say(t("ed.p26.pos.copied"));
      again();
    });
    copy.dataset("act", "posCopy");
    acts.append(copy);
    if (hasPlaceCopy(ed)) {
      const dom::El paste = iconButton("ed-wide", "paste", t("ed.p26.pos.paste"), "", [this] {
        if (!pastePlace(*host.editor)) again();
      });
      paste.dataset("act", "posPaste");
      const dom::El turn = iconButton("ed-wide", "rotate", t("ed.p26.pos.pasteTurn"), "", [this] {
        if (!pastePlace(*host.editor, false, true, false)) again();
      });
      turn.dataset("act", "posPasteTurn");
      acts.append(paste);
      if (object) acts.append(turn);
    }
    box.append(acts);
  }
  // attach to
  if (object) {
    box.append(el("h4", "", t("ed.p26.att.title")));
    if (o.on) {
      const char* what = o.on->k == "wall" ? "ed.p26.att.onWall" : o.on->k == "roof" ? "ed.p26.att.onRoof" : "ed.p26.att.onTop";
      const dom::El said = el("p", "ed-muted ed-att-now", t(what));
      said.dataset("on", o.on->k);
      box.append(said);
    }
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const dom::El wall = iconButton(std::string("ed-wide") + (tool == "wall" ? " on" : ""), "kindBuilding", t("ed.p26.pos.wall"), t("ed.p26.att.wallHint"), [this] {
      tool = tool == "wall" ? std::string() : std::string("wall");
      again();
    });
    wall.dataset("act", "attWall");
    const dom::El top = iconButton(std::string("ed-wide") + (tool == "top" ? " on" : ""), "up", t("ed.p26.att.top"), t("ed.p26.att.topHint"), [this] {
      tool = tool == "top" ? std::string() : std::string("top");
      again();
    });
    top.dataset("act", "attTop");
    acts.append(wall, top);
    if (o.on || o.dy || o.pitch || o.roll) {
      const dom::El ground = iconButton("ed-wide", "down", t("ed.p26.att.ground"), "", [this] {
        tool.clear();
        if (!detach(*host.editor, true)) again();
      });
      ground.dataset("act", "attGround");
      acts.append(ground);
    }
    box.append(acts);
  }
  // "Select several": where one looks for it
  {
    const dom::El several = iconButton("ed-wide", "select", t("ed.select"), t("ed.p26.severalHint"), [this] {
      host.editor->adding = true;
      if (host.selectSeveral) host.selectSeveral();
      if (host.say) host.say(t("ed.p26.severalHint"));
    });
    several.dataset("act", "several");
    box.append(several);
    // a thing of a named group: all of it
    const std::string g = groupOf(thing);
    if (!g.empty()) {
      const dom::El all = iconButton("ed-wide", "alike", t("ed.p26.group.selectAll", {{"name", g}}), "", [this] {
        if (!selectGroup(*host.editor)) again();
      });
      all.dataset("act", "groupSelect");
      box.append(all);
    }
  }
  into.append(box);
}

void PlaceUi::many(const dom::El& into, const std::vector<Thing>& things) {
  if (!host.editor || things.size() < 2) return;
  const dom::El box = el("div", "ed-pos ed-pos-many");
  box.dataset("box", "together");
  box.append(el("h4", "", t("ed.p26.many.title")));
  // the offset: typed, then applied to all
  static const char* const KEYS[3] = {"dx", "dy", "dz"};
  static const char* const LABELS[3] = {"ed.p26.pos.dx", "ed.p26.pos.dy", "ed.p26.pos.dz"};
  for (int i = 0; i < 3; i++)
    box.append(numberRow(std::string("many:") + KEYS[i], t(LABELS[i]), offset[static_cast<size_t>(i)], lenStep, "m", 2 + (lenStep < 0.1 ? 1 : 0), [this, i](double v) {
      offset[static_cast<size_t>(i)] = std::clamp(v, -5000.0, 5000.0);
      again();
    }));
  {
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const dom::El go = iconButton("ed-wide", "move", t("ed.p26.many.offset"), "", [this] {
      Editor& e = *host.editor;
      if (!offsetThings(e, chosen(e), offset[0], offset[1], offset[2])) again();
    });
    go.dataset("act", "manyOffset");
    go.disabled(std::hypot(offset[0], offset[2]) < 0.005 && std::abs(offset[1]) < 0.0005);
    acts.append(go);
    box.append(acts);
  }
  // turned round the middle
  box.append(numberRow("many:turn", t("ed.p26.many.turn"), turnBy, 15, "°", 1, [this](double v) {
    turnBy = std::clamp(v, -360.0, 360.0);
    again();
  }));
  {
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const dom::El left = iconButton("ed-wide", "turnLeft", t("ed.p26.many.turnLeft"), "", [this] {
      Editor& e = *host.editor;
      if (!turnThings(e, chosen(e), turnBy)) again();
    });
    left.dataset("act", "manyTurnLeft");
    const dom::El right = iconButton("ed-wide", "turnRight", t("ed.p26.many.turnRight"), "", [this] {
      Editor& e = *host.editor;
      if (!turnThings(e, chosen(e), -turnBy)) again();
    });
    right.dataset("act", "manyTurnRight");
    acts.append(left, right);
    box.append(acts);
  }
  // larger, smaller – from the middle
  box.append(numberRow("many:size", t("ed.p26.many.size"), sizeBy, 10, "%", 0, [this](double v) {
    sizeBy = std::clamp(v, 1.0, 1000.0);
    again();
  }));
  {
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const dom::El go = iconButton("ed-wide", "widen", t("ed.p26.many.sizeGo"), "", [this] {
      Editor& e = *host.editor;
      if (!scaleThings(e, chosen(e), sizeBy / 100)) again();
    });
    go.dataset("act", "manySize");
    go.disabled(std::abs(sizeBy - 100) < 1e-6);
    acts.append(go);
    box.append(acts);
  }
  // in a line
  {
    box.append(el("h4", "", t("ed.p26.align.title")));
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const auto align = [&](const char* how, const char* icon, const char* label) {
      const dom::El b = iconButton("ed-wide", icon, t(label), "", [this, how = std::string(how)] {
        Editor& e = *host.editor;
        if (alignThings(e, chosen(e), how)) refreshChosen(e);
        again();
      });
      b.dataset("act", std::string("align:") + how);
      acts.append(b);
    };
    align("line", "line", "ed.p26.align.line");
    align("gaps", "rows", "ed.p26.align.gaps");
    align("x", "up", "ed.p26.align.x");
    align("z", "right", "ed.p26.align.z");
    align("height", "section", "ed.p26.align.height");
    box.append(acts);
    box.append(el("small", "ed-muted", t("ed.p26.align.hint")));
  }
  // a named group
  {
    std::string name;
    bool same = true, any = false;
    for (const Thing& th : things) {
      if (th.kind != "object") continue;
      const std::string g = groupOf(th);
      if (!any) name = g;
      same = same && g == name;
      any = true;
    }
    if (any) {
      box.append(el("h4", "", t("ed.p26.group.title")));
      if (same && !name.empty()) {
        const dom::El said = el("p", "ed-muted ed-group-name", t("ed.p26.group.named", {{"name", name}}));
        said.dataset("group", name);
        box.append(said);
        const dom::El input = el("input", "ed-text ed-group-input");
        input.type("text");
        input.setAttribute("maxlength", "60");
        input.setAttribute("aria-label", t("ed.p26.group.title"));
        input.value(name);
        input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
        input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
        input.onchange([this, input] {
          Editor& e = *host.editor;
          const std::string to = input.value();
          if (to.empty() || !nameGroup(e, chosen(e), to)) again();
        });
        box.append(input);
        const dom::El none = iconButton("ed-wide", "cut", t("ed.p26.group.ungroup"), "", [this] {
          Editor& e = *host.editor;
          if (!nameGroup(e, chosen(e), "")) again();
        });
        none.dataset("act", "ungroup");
        box.append(none);
      } else {
        const dom::El keep = iconButton("ed-wide", "join", t("ed.p26.group.keep"), t("ed.p26.group.hint"), [this] {
          Editor& e = *host.editor;
          if (!nameGroup(e, chosen(e), freeGroupName(e.world(), t("ed.p26.group.title")))) again();
        });
        keep.dataset("act", "group");
        box.append(keep);
        box.append(el("small", "ed-muted", t("ed.p26.group.hint")));
      }
    }
  }
  into.append(box);
}

bool PlaceUi::rayTapped(const Vector3& origin, const Vector3& dir) {
  if (!host.editor) return false;
  Editor& ed = *host.editor;
  const PickWorld w = ed.world();
  if (tool == "wall") {
    tool.clear();
    const std::optional<WallHit> hit = pickWall(origin, dir, w);
    if (!hit) {
      if (host.say) host.say(t("ed.p26.att.noWall"));
    } else if (!attachToWallSnapped(ed, *hit)) {
      if (host.say) host.say(t("ed.p26.att.noWall"));
    }
    again();
    return true;
  }
  if (tool == "top") {
    tool.clear();
    PickFilter f;
    f.roads = false;
    f.trees = false;
    const std::optional<Thing> under = pickThing(origin, dir, w, f);
    bool ok = false;
    if (under && under->kind == "building") ok = attachToRoof(ed, *under, under->x, under->z);
    else if (under && under->editable() && (under->kind == "object" || under->kind == "parked")) ok = attachOnTop(ed, *under);
    if (!ok && host.say) host.say(t("ed.p26.att.noTop"));
    again();
    return true;
  }
  // a model that is being put down and tapped onto a wall: fixed to it at once (assisted placing's "walls")
  if (host.placing && assistOf(ed).stick) {
    const std::string asset = host.placing();
    if (asset.empty()) return false;
    const std::optional<WallHit> hit = pickWall(origin, dir, w);
    if (!hit) return false;
    if (!placeOnWall(ed, asset, *hit, host.placingSize ? host.placingSize() : 1)) return false;
    if (host.placed) host.placed();
    frame = PlaceFrame::Wall;
    again();
    return true;
  }
  return false;
}

void PlaceUi::endGhost() {
  if (ghost_ && ghost_->parent) ghost_->parent->remove(ghost_);
  ghost_ = nullptr;
  ghostOf_.clear();
  ghostAs_.reset();
  ghostWall_.reset();
  ghostAt_.reset();
}

void PlaceUi::dragging(const Vector3& origin, const Vector3& dir, const std::array<double, 3>* at) {
  if (!host.editor) return;
  Editor& ed = *host.editor;
  if (!ed.selected || !ed.others.empty() || ed.selected->kind != "object" || !ed.selected->editable()) {
    endGhost();
    return;
  }
  const Thing t = *ed.selected;
  const AssistSettings aid = assistOf(ed);
  ghostWall_.reset();
  ghostAt_.reset();
  ghostAs_.reset();
  // a wall under the finger: on the wall (a model only – the game's own small things stand on the ground)
  const bool model = t.record.at("a").isString() || t.record.at("k").asStr() == "model";
  if (model && aid.stick) {
    if (std::optional<WallHit> hit = pickWall(origin, dir, ed.world())) {
      ghostAs_ = previewOnWall(ed, t, *hit);
      if (ghostAs_) ghostWall_ = std::move(hit);
    }
  }
  if (!ghostAs_ && at) {
    // on the ground: where the placing aid would put it
    Json rec = t.record;
    rec.set("x", Json(std::round((*at)[0] * 100) / 100));
    rec.set("z", Json(std::round((*at)[2] * 100) / 100));
    rec.object.erase("on");
    rec.object.erase("y");
    if (aid.on) nextFreePlace(ed, t.kind, rec, t.ref, aid);
    ghostAt_ = std::array<double, 2>{rec.at("x").asNum(), rec.at("z").asNum()};
    ghostAs_ = previewAt(ed, t, (*ghostAt_)[0], (*ghostAt_)[1]);
  }
  if (!ghostAs_ || !model) {
    if (ghost_ && ghost_->parent) ghost_->parent->remove(ghost_);
    ghost_ = nullptr;
    ghostOf_.clear();
    return;
  }
  const TileObject& o = *ghostAs_;
  const std::string asset = o.a.value_or("");
  if (!ghost_ || ghostOf_ != asset) {
    if (ghost_ && ghost_->parent) ghost_->parent->remove(ghost_);
    ghost_ = AssetModels::get().instance(asset, o.tex ? &*o.tex : nullptr);
    ghost_->name = "editor:ghost";
    ghostOf_ = asset;
    if (Object3D* scene = host.scene ? host.scene() : nullptr) scene->add(ghost_);
  }
  const std::array<double, 3> size = objectScale(o);
  ghost_->position.set(o.x, objectY(o), o.z);
  ghost_->rotation.set(o.pitch.value_or(0), o.yaw.value_or(0), o.roll.value_or(0), Euler::YXZ);
  ghost_->scale.set(size[0], size[1], size[2]);
}

bool PlaceUi::dropped(bool cancelled) {
  const std::optional<WallHit> wall = ghostWall_;
  const std::optional<std::array<double, 2>> at = ghostAt_;
  endGhost();
  if (cancelled || !host.editor) return false;
  Editor& ed = *host.editor;
  if (!ed.selected || ed.selected->kind != "object" || !ed.selected->editable()) return false;
  if (wall) {
    if (!attachToWallSnapped(ed, *wall)) {
      if (host.say) host.say(t("ed.p26.att.noWall"));
      return false;
    }
    frame = PlaceFrame::Wall;
    return true;
  }
  // dragged off what it was fixed to: it stands free where it was dropped (the placing aid asked, as the ghost showed)
  if (at && ed.selected->record.at("on").isObject()) {
    Json v = Json::makeObject();
    v.set("x", Json((*at)[0]));
    v.set("z", Json((*at)[1]));
    v.set("on", Json());
    v.set("dy", Json());
    return ed.place(v, "ed.step.move");
  }
  return false;
}

void PlaceUi::toolBar(const dom::El& into) {
  if (tool.empty()) return;
  into.append(el("span", "ed-tool-words", t(tool == "wall" ? "ed.p26.att.wallHint" : "ed.p26.att.topHint")));
  const dom::El no = iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancel(); });
  no.dataset("act", "attCancel");
  into.append(no);
}

}  // namespace fs::ed
