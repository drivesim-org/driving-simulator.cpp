// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/shell.h"

#include <cmath>

#include "core/js.h"
#include "game/spawnplace.h"
#include "platform/plat.h"
#include "ui/editor/texts.h"

namespace fs::ed {

namespace {

using dom::el;

/** a tap: let go within this time (ms) and this distance (px) of where it came down (as ui/worldtap.cpp) */
const double TAP_MS = 450;
const double TAP_PX = 10;
const double PI = 3.14159265358979323846;

/** an angle in degrees, 0 … 360 */
double wrap360(double deg) {
  const double m = std::fmod(deg, 360);
  return m < 0 ? m + 360 : m;
}

/** a number as the inspector writes it: no more decimals than its step has */
std::string numberText(double v, double step) {
  if (step >= 1) return jsNumberText(std::round(v));
  // (a quarter of a metre has two decimals)
  if (step < 0.1 || std::abs(step * 10 - std::round(step * 10)) > 1e-9) return jsNumberText(std::round(v * 100) / 100);
  return jsNumberText(std::round(v * 10) / 10);
}

/** a sign's plates as one line of words, and back */
std::string platesText(const Json& s) {
  std::string out;
  if (s.isArray())
    for (const Json& p : s.array) out += (out.empty() ? "" : " ") + p.asStr();
  return out;
}

Json platesOf(const std::string& text) {
  Json a = Json::makeArray();
  std::string word;
  for (size_t i = 0; i <= text.size(); i++) {
    const char c = i < text.size() ? text[i] : ' ';
    if (c == ' ' || c == ',' || c == ';' || c == '\t' || c == '\n') {
      if (!word.empty()) a.push(Json(word));
      word.clear();
    } else {
      word += c;
    }
  }
  return a;
}

}  // namespace

std::string Shell::t(const std::string& key, const TrParams& params) const { return text(key, host.lang ? host.lang() : std::string("en"), params); }

dom::El Shell::button(const std::string& cls, const std::string& icon, const std::string& key, std::function<void()> run) {
  const std::string words = key.empty() ? std::string() : t(key);
  const dom::El b = el("button", "ed-btn " + cls, icon);
  b.type("button");
  if (!words.empty()) {
    b.title(words);
    b.setAttribute("aria-label", words);
  }
  b.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  b.onclick([run = std::move(run)](dom::Event& e) {
    e.stopPropagation();
    if (run) run();
  });
  return b;
}

Shell::Shell(ShellHost host_) : host(std::move(host_)) {
  root = el("div", "ed-root");
  root.hidden(true);
  bar = el("div", "ed-bar");
  inspector = el("div", "ed-inspector");
  panel = el("div", "ed-panel");
  panel.hidden(true);
  hint = el("div", "ed-hint");
  mark = el("div", "ed-mark");
  mark.hidden(true);
  dialog = el("div", "ed-dialog");
  dialog.hidden(true);
  for (const dom::El& part : {bar, inspector, panel, dialog}) part.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  touch = el("div", "ed-touch");
  root.append(touch, mark, bar, hint, panel, inspector, dialog);
  host.ui.append(root);

  const std::shared_ptr<bool> live = alive;
  // (the fingers land on the editor's own layer over the picture: the drive's controls and the tap bar under it get none)
  const dom::El c = touch;
  c.on("pointerdown", [this, live](dom::Event& e) {
    if (*live && on) pointerDown(e);
  });
  dom::window().on("pointermove", [this, live](dom::Event& e) {
    if (*live && on) pointerMove(e);
  });
  dom::window().on("pointerup", [this, live](dom::Event& e) {
    if (*live && on) pointerUp(e, false);
  });
  dom::window().on("pointercancel", [this, live](dom::Event& e) {
    if (*live && on) pointerUp(e, true);
  });
  c.on("wheel", [this, live](dom::Event& e) {
    if (!*live || !on) return;
    e.preventDefault();
    view.zoom(std::exp(e.deltaY * 0.0012));
  });
  if (host.editor)
    host.editor->onChange = [this, live] {
      if (*live && on) refresh();
    };
}

Shell::~Shell() {
  *alive = false;
  if (host.editor) host.editor->onChange = nullptr;
  root.remove();
}

void Shell::open(double x, double y, double z) {
  const Vector3& eye = host.camera->position;
  view.lookAt(x, y, z, eye.x, eye.y, eye.z);
  view.settle(host.heightAt);
  on = true;
  moving = false;
  open_.clear();
  downs.clear();
  root.hidden(false);
  // (the words of the player's language, once they have arrived – English until then)
  const std::string lang = host.lang ? host.lang() : std::string("en");
  if (!haveTexts(lang)) words(lang).detach();
  refresh();
}

Task<void> Shell::words(std::string lang) {
  const std::shared_ptr<bool> live = alive;
  co_await loadTexts(lang);
  if (*live && on) refresh();
}

void Shell::close() {
  on = false;
  moving = false;
  moveAt = std::nullopt;
  downs.clear();
  closeDialog();
  root.hidden(true);
}

void Shell::refresh() {
  drawBar();
  drawInspector();
  drawPanel();
  const Editor& ed = *host.editor;
  hint.textContent(moving ? t("ed.hint.move") : ed.adding ? t("ed.hint.more") : ed.selected ? std::string() : t("ed.hint.select"));
  hint.hidden(hint.textContent().empty());
}

void Shell::drawBar() {
  Editor& ed = *host.editor;
  bar.replaceChildren();
  leaveBtn = button("ed-leave", "✕", "ed.close", [this] { askLeave(); });
  undoBtn = button("", "↶", "ed.undo", [this] { host.editor->undo(); });
  undoBtn.disabled(!ed.session.canUndo());
  redoBtn = button("", "↷", "ed.redo", [this] { host.editor->redo(); });
  redoBtn.disabled(!ed.session.canRedo());
  count = el("span", "ed-count", ed.session.empty() ? t("ed.title") : t("ed.count", {{"n", static_cast<double>(ed.session.cursor)}}));
  viewBtn = button(view.top ? "on" : "", view.top ? "⬒" : "⬓", view.top ? "ed.camOrbit" : "ed.camTop", [this] {
    view.setTop(!view.top);
    refresh();
  });
  const auto toggle = [this](const std::string& which) {
    open_ = open_ == which ? std::string() : which;
    refresh();
  };
  // S2: a tap adds to the selection (the picture: one thing marked, another one joining it)
  manyBtn = button(ed.adding ? "on" : "", "", "ed.selectMore", [this] {
    host.editor->adding = !host.editor->adding;
    refresh();
  });
  manyBtn.innerHTML(
      "<svg viewBox=\"0 0 24 24\" width=\"24\" height=\"24\" aria-hidden=\"true\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\">"
      "<rect x=\"3\" y=\"3\" width=\"11\" height=\"11\" rx=\"2\"/><path d=\"M10 18v1a2 2 0 0 0 2 2h7a2 2 0 0 0 2-2v-7a2 2 0 0 0-2-2h-1\" stroke-dasharray=\"3 3\"/><path d=\"M8.5 6v5M6 8.5h5\"/></svg>");
  manyBtn.setAttribute("aria-pressed", ed.adding ? "true" : "false");
  addBtn = button(open_ == "add" ? "on" : "", "＋", "ed.add", [toggle] { toggle("add"); });
  layersBtn = button(open_ == "layers" ? "on" : "", "▦", "ed.layers", [toggle] { toggle("layers"); });
  changesBtn = button(open_ == "changes" ? "on" : "", "☰", "ed.changes", [toggle] { toggle("changes"); });
  doneBtn = button("ed-done", t("ed.done"), "", [this] { askDone(); });
  doneBtn.disabled(ed.session.empty());
  bar.append(leaveBtn, undoBtn, redoBtn, count, viewBtn, manyBtn, addBtn, layersBtn, changesBtn, doneBtn);
}

void Shell::drawPanel() {
  Editor& ed = *host.editor;
  panel.replaceChildren();
  panel.hidden(open_.empty());
  if (open_.empty()) return;
  if (open_ == "add") {
    panel.append(el("h3", "", t("ed.add")));
    const dom::El row = el("div", "ed-choices");
    for (const char* kind : {"sign", "object", "tree"}) {
      const std::string k = kind;
      row.append(button("ed-wide", t(kindLabel(k)), "", [this, k] {
        // (where the view looks: in the middle of the picture)
        open_.clear();
        host.editor->add(k, view.x, view.z);
        refresh();
      }));
    }
    panel.append(row);
  } else if (open_ == "layers") {
    panel.append(el("h3", "", t("ed.layers")));
    for (const LayerInfo& l : layerList()) {
      const bool shown = ed.layerShown(l.id);
      const std::string id = l.id;
      const dom::El b = button(std::string("ed-wide ed-check") + (shown ? " on" : ""), (shown ? "☑ " : "☐ ") + t(l.label), "", [this, id, shown] { host.editor->showLayer(id, !shown); });
      b.setAttribute("aria-pressed", shown ? "true" : "false");
      b.dataset("layer", id);
      panel.append(b);
    }
  } else {
    panel.append(el("h3", "", t("ed.changes")));
    if (ed.session.empty()) panel.append(el("p", "ed-muted", t("ed.noChanges")));
    const dom::El list = el("ol", "ed-steps");
    for (size_t i = 0; i < ed.session.cursor; i++) {
      const Step& s = ed.session.steps[i];
      // (what it was about: a kind has a name in the player's language, anything else is said as it is)
      const std::string what = s.label == "ed.step.add" ? t(kindLabel(s.what)) : s.what;
      list.append(el("li", "", t(s.label, {{"what", what}})));
    }
    panel.append(list);
  }
}

void Shell::drawInspector() {
  Editor& ed = *host.editor;
  inspector.replaceChildren();
  if (!ed.selected) {
    inspector.hidden(true);
    moving = false;
    return;
  }
  inspector.hidden(false);
  const Thing& thing = *ed.selected;
  const dom::El head = el("div", "ed-head");
  head.append(el("strong", "", t(kindLabel(thing.kind))));
  const bool many = !ed.others.empty();
  if (many) head.append(el("span", "ed-muted ed-many", t("ed.selected", {{"n", static_cast<double>(ed.selectedCount())}})));
  else if (!thing.label.empty()) head.append(el("span", "ed-muted", thing.label));
  head.append(button("ed-small", "✕", "ed.cancel", [this] { host.editor->select(std::nullopt); }));
  inspector.append(head);
  if (!thing.editable()) {
    inspector.append(el("p", "ed-muted", t("ed.notEditable")));
    return;
  }
  const bool placed = thing.kind == "sign" || thing.kind == "object" || thing.kind == "tree";
  if (thing.kind == "edge") {
    // S2: the roads that belong to this one, into the selection
    const dom::El acts = el("div", "ed-actions ed-road-more");
    acts.append(button("ed-wide", t("ed.road.toJunctions"), "", [this] { host.editor->selectConnected(false); }), button("ed-wide", t("ed.road.street"), "", [this] { host.editor->selectConnected(true); }));
    inspector.append(acts);
    inspector.append(el("small", "ed-muted", t("ed.road.arrow")));
  }
  if (placed && !many) {
    const dom::El acts = el("div", "ed-actions");
    acts.append(button(std::string("ed-wide") + (moving ? " on" : ""), "✥ " + t("ed.move"), "", [this] {
                  moving = !moving;
                  refresh();
                }),
                button("ed-wide", "⧉ " + t("ed.duplicate"), "", [this] { host.editor->duplicate(); }), button("ed-wide ed-danger", "🗑 " + t("ed.delete"), "", [this] {
                  moving = false;
                  host.editor->remove();
                }));
    inspector.append(acts);
  }
  for (const Property& p : propertiesOf(thing.kind)) {
    // (several selected: the value they share – where they differ the row says so, and the first one's is what a step starts from)
    const Json shared = many ? ed.common(p.key) : Json();
    const bool mixed = many && shared.isNull();
    const Json& now = patch::memberAt(thing.record, p.key);
    const dom::El row = el("div", "ed-row");
    if (mixed) row.toggleClass("ed-mixed", true);
    row.dataset("key", p.key);
    row.append(el("label", "", t(p.label)));
    const std::string key = p.key;
    switch (p.type) {
      case PropType::Number: {
        const double v = now.isNumber() ? now.number : 0;
        const double lo = p.min, hi = p.max, step = p.step;
        const auto put = [this, key, lo, hi](double to) { host.editor->set(key, Json(std::round(std::max(lo, std::min(hi, to)) * 100) / 100)); };
        // (the stepper keeps together: − value + in one piece, under its label where the sheet is narrow)
        const dom::El ctl = el("div", "ed-ctl");
        ctl.append(button("ed-step", "−", "", [put, v, step] { put(v - step); }), el("output", "", mixed ? t("ed.mixed") : (v == 0 && lo == 0 && p.unit == "km/h" ? t("ed.none") : numberText(v, step) + (p.unit.empty() ? "" : " " + p.unit))),
                   button("ed-step", "+", "", [put, v, step] { put(v + step); }));
        row.append(ctl);
        break;
      }
      case PropType::Angle: {
        // (the record has radians, counted the way a vehicle's yaw is; the player sees whole degrees)
        const double rad = now.isNumber() ? now.number : 0;
        const double deg = wrap360(std::round(rad * 180 / PI));
        const auto put = [this, key](double degrees) { host.editor->set(key, Json(std::round(wrap360(degrees) * PI / 180 * 10000) / 10000)); };
        const dom::El ctl = el("div", "ed-ctl");
        ctl.append(button("ed-step", "⟲", "", [put, deg] { put(deg + 15); }), el("output", "", jsNumberText(deg) + "°"), button("ed-step", "⟳", "", [put, deg] { put(deg - 15); }));
        row.append(ctl);
        break;
      }
      case PropType::Choice: {
        const dom::El set = el("div", "ed-choices");
        for (const PropOption& o : p.options) {
          const bool is = !mixed && now.isNumber() && now.number == o.value;
          const double value = o.value;
          set.append(button(std::string("ed-choice") + (is ? " on" : ""), o.plain ? o.label : t(o.label), "", [this, key, value] { host.editor->set(key, Json(value)); }));
        }
        row.append(set);
        break;
      }
      case PropType::Toggle: {
        const bool is = !mixed && (now.isNumber() ? now.number != 0 : now.isBool() && now.boolean);
        row.append(button(std::string("ed-choice") + (is ? " on" : ""), mixed ? "◪" : is ? "☑" : "☐", "", [this, key, is] { host.editor->set(key, Json(is ? 0 : 1)); }));
        break;
      }
      case PropType::Text:
      case PropType::Plates: {
        const bool plates = p.type == PropType::Plates;
        const dom::El input = el("input", "ed-text");
        input.type("text");
        input.value(mixed ? std::string() : plates ? platesText(now) : now.asStr());
        if (plates) input.placeholder("274-30 1040-30");
        else if (mixed) input.placeholder(t("ed.mixed"));
        input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
        // (keys typed here are words, not the game's keys)
        input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
        input.onchange([this, key, plates, input] {
          const std::string v = input.value();
          if (plates) {
            const Json list = platesOf(v);
            // (a post without a plate is no sign: left as it was)
            if (!list.array.empty()) host.editor->set(key, list);
            else refresh();
          } else {
            host.editor->set(key, Json(v));
          }
        });
        row.append(input);
        if (plates) row.append(el("small", "ed-muted", t("ed.prop.platesHint")));
        break;
      }
    }
    inspector.append(row);
  }
}

void Shell::closeDialog() {
  dialog.replaceChildren();
  dialog.hidden(true);
}

void Shell::askDone() {
  Editor& ed = *host.editor;
  if (ed.session.empty()) return;
  dialog.replaceChildren();
  const dom::El box = el("div", "ed-box");
  box.append(el("h3", "", t("ed.done.title")), el("p", "", t("ed.done.text", {{"n", static_cast<double>(ed.session.cursor)}})));
  const dom::El name = el("input", "ed-text");
  name.type("text");
  name.placeholder(t("ed.done.name"));
  name.value(ed.session.title);
  name.setAttribute("maxlength", "80");
  name.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  const dom::El label = el("label", "ed-name", t("ed.done.name"));
  label.append(name);
  const dom::El buttons = el("div", "ed-actions");
  buttons.append(button("ed-wide", t("ed.cancel"), "", [this] { closeDialog(); }), button("ed-wide ed-done", t("ed.done.save"), "", [this, name] {
                   const std::optional<Finished> f = host.editor->finish(name.value());
                   closeDialog();
                   if (!f) return;
                   if (!f->stored) {
                     // (the file was handed out all the same: said, and the editor stays open)
                     hint.textContent(t("ed.done.failed"));
                     hint.hidden(false);
                     return;
                   }
                   const std::string file = f->fileName;
                   if (host.leave) host.leave(t("ed.done.saved", {{"file", file}}));
                 }));
  box.append(label, buttons);
  dialog.append(box);
  dialog.hidden(false);
}

void Shell::askLeave() {
  // (nothing was changed: nothing to ask)
  if (host.editor->session.empty()) {
    if (host.leave) host.leave("");
    return;
  }
  dialog.replaceChildren();
  const dom::El box = el("div", "ed-box");
  box.append(el("h3", "", t("ed.leave.title")), el("p", "", t("ed.leave.text")));
  const dom::El buttons = el("div", "ed-actions");
  buttons.append(button("ed-wide", t("ed.leave.stay"), "", [this] { closeDialog(); }), button("ed-wide", t("ed.leave.go"), "", [this] {
                   closeDialog();
                   if (host.leave) host.leave("");
                 }));
  box.append(buttons);
  dialog.append(box);
  dialog.hidden(false);
}

// --- the hands on the picture -------------------------------------------------------------------------

bool Shell::rayAt(double cx, double cy) {
  const dom::Rect r = host.canvas.getBoundingClientRect();
  if (r.width == 0 || r.height == 0) return false;
  ray.setFromCamera(Vector2(((cx - r.left) / r.width) * 2 - 1, -((cy - r.top) / r.height) * 2 + 1), *host.camera);
  return true;
}

void Shell::tap(double cx, double cy) {
  if (!rayAt(cx, cy)) return;
  moving = false;
  host.editor->tap(ray.ray.origin, ray.ray.direction);
}

void Shell::pointerDown(dom::Event& e) {
  downs[e.pointerId] = Down{e.clientX, e.clientY, e.clientX, e.clientY, plat::nowMs(), e.pointerType == "mouse" && e.button != 0};
  if (downs.size() == 1) dragged = false;
  else dragged = true;
}

void Shell::pointerMove(dom::Event& e) {
  const auto it = downs.find(e.pointerId);
  if (it == downs.end()) return;
  Down& d = it->second;
  const dom::Rect r = host.canvas.getBoundingClientRect();
  if (r.height == 0) return;
  const double dx = (e.clientX - d.x) / r.height, dy = (e.clientY - d.y) / r.height;
  if (std::hypot(e.clientX - d.x0, e.clientY - d.y0) > TAP_PX) dragged = true;
  if (downs.size() == 1) {
    if (moving && host.editor->selected && !d.mouseOther) {
      // the thing goes with the finger: where the ray through it meets the ground
      if (dragged && rayAt(e.clientX, e.clientY)) {
        const Vector3& o = ray.ray.origin;
        const Vector3& dir = ray.ray.direction;
        const std::optional<GroundPoint> g = rayGround(o.x, o.y, o.z, dir.x, dir.y, dir.z, host.heightAt, 2500);
        if (g) moveAt = std::array<double, 3>{g->x, g->y, g->z};
      }
    } else if (dragged) {
      // (the other mouse button moves the place looked at, as two fingers do)
      if (d.mouseOther) view.pan(dx, dy);
      else view.drag(dx, dy, r.width / r.height);
    }
  } else if (downs.size() == 2) {
    // two fingers: the picture goes with their middle, and their distance zooms
    const Down* other = nullptr;
    for (const auto& entry : downs)
      if (entry.first != e.pointerId) other = &entry.second;
    if (other) {
      const double before = std::hypot(d.x - other->x, d.y - other->y);
      const double after = std::hypot(e.clientX - other->x, e.clientY - other->y);
      if (before > 1 && after > 1) view.zoom(before / after);
      view.pan(dx / 2, dy / 2);
    }
  }
  d.x = e.clientX;
  d.y = e.clientY;
}

void Shell::pointerUp(dom::Event& e, bool cancelled) {
  const auto it = downs.find(e.pointerId);
  if (it == downs.end()) return;
  const Down d = it->second;
  downs.erase(it);
  if (moveAt) {
    const std::array<double, 3> at = *moveAt;
    moveAt = std::nullopt;
    if (!cancelled) {
      moving = false;
      host.editor->moveTo(at[0], at[2]);
      refresh();
    }
    return;
  }
  if (cancelled || dragged || d.mouseOther || !downs.empty()) return;
  if (plat::nowMs() - d.t > TAP_MS) return;
  tap(e.clientX, e.clientY);
}

void Shell::frame(Camera& cam) {
  if (!on) return;
  view.settle(host.heightAt);
  double ex = 0, ey = 0, ez = 0;
  view.eye(ex, ey, ez);
  // (never under the ground between the eye and the place)
  const double g = host.heightAt ? host.heightAt(ex, ez) : JS_NAN;
  if (g == g && ey < g + 1.5) ey = g + 1.5;
  cam.near = 0.5;
  cam.fov = view.fov();
  cam.position.set(ex, ey, ez);
  // (straight down has no "up" of its own: north – or the way the view was turned – is up on the screen)
  if (view.top) cam.up.set(-std::sin(view.yaw), 0, -std::cos(view.yaw));
  else cam.up.set(0, 1, 0);
  cam.lookAt(view.x, view.y, view.z);
  cam.updateProjectionMatrix();
  cam.updateMatrixWorld(true);
  // the mark of what is selected (or of where it is being moved to)
  const Editor& ed = *host.editor;
  if (!ed.selected) {
    mark.hidden(true);
    return;
  }
  Vector3 p(ed.selected->x, ed.selected->y, ed.selected->z);
  if (moveAt) p.set((*moveAt)[0], (*moveAt)[1], (*moveAt)[2]);
  p.project(cam);
  const bool off = p.z > 1 || std::abs(p.x) > 1.05 || std::abs(p.y) > 1.05;
  mark.hidden(off);
  if (off) return;
  const dom::Rect r = host.canvas.getBoundingClientRect();
  const dom::Rect u = host.ui.getBoundingClientRect();
  mark.style("left", jsStr(r.left - u.left + ((p.x + 1) / 2) * r.width) + "px");
  mark.style("top", jsStr(r.top - u.top + ((1 - p.y) / 2) * r.height) + "px");
  mark.toggleClass("moving", moveAt.has_value());
  // S2: a road's mark is an arrow the way the road runs ("forwards")
  const Json& dx = ed.selected->record.at("_dx");
  const bool road = ed.selected->kind == "edge" && dx.isNumber();
  mark.toggleClass("ed-arrow", road);
  if (road) {
    Vector3 q(ed.selected->x + dx.number * 6, ed.selected->y, ed.selected->z + ed.selected->record.at("_dz").asNum() * 6);
    q.project(cam);
    const double ax = (q.x - p.x) * r.width, ay = -(q.y - p.y) * r.height;
    mark.style("transform", "rotate(" + jsStr(std::round(std::atan2(ay, ax) * 180 / PI)) + "deg)");
  } else {
    mark.style("transform", "");
  }
}

}  // namespace fs::ed
