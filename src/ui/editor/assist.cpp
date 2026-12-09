// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/assist.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "editor/tools/place3d.h"
#include "ui/editor/icons.h"
#include "ui/editor/position.h"

namespace fs::ed {

namespace {

using dom::el;

/** the four corners of what a box covers seen from above (x, z, …): along its own level axes */
std::vector<double> footprint(const patch::ObjectBox& b) {
  // (a tipped box: the upright box round it, turned as its x axis lies on the ground)
  double ux = b.axis[0][0], uz = b.axis[0][2];
  const double len = std::hypot(ux, uz);
  if (len < 1e-6) {
    ux = 1;
    uz = 0;
  } else {
    ux /= len;
    uz /= len;
  }
  const double hu = b.reach({ux, 0, uz}), hv = b.reach({-uz, 0, ux});
  std::vector<double> out;
  for (const auto& [su, sv] : std::vector<std::pair<double, double>>{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}) {
    out.push_back(b.c[0] + ux * hu * su - uz * hv * sv);
    out.push_back(b.c[2] + uz * hu * su + ux * hv * sv);
  }
  return out;
}

}  // namespace

AssistUi::AssistUi(AssistHost h) : host(std::move(h)) {}

const InTheWay& AssistUi::inTheWay() const {
  const Editor& ed = *host.editor;
  std::string key;
  if (ed.selected && ed.others.empty() && ed.selected->kind == "object" && ed.selected->editable() && !ed.selected->record.at("on").isObject()) {
    const PickWorld w = ed.world();
    key = ed.selected->record.stringify() + "|" + std::to_string(ed.session.cursor) + "|" + std::to_string(ed.session.steps.size()) + "|" + std::to_string(w.patches ? w.patches->version : 0) + "|" +
          assistOf(ed).toText();
  }
  if (key == foundFor_) return found_;
  foundFor_ = key;
  found_ = InTheWay();
  drawn_.clear();
  if (key.empty()) return found_;
  found_ = tooNear(ed, ed.selected->kind, ed.selected->record, ed.selected->ref, assistOf(ed));
  if (found_.any()) {
    const auto red = [&](const Thing& th, bool own) {
      const std::optional<patch::ObjectBox> box = boxOf(th);
      if (!box) return;
      ShellOutline o;
      o.xz = footprint(*box);
      o.closed = true;
      o.active = own;
      o.cls = "warn";
      drawn_.push_back(std::move(o));
    };
    red(*ed.selected, true);
    for (const Thing& th : found_.things) red(th, false);
  }
  return found_;
}

std::vector<ShellOutline> AssistUi::outlines() const {
  if (!host.editor) return {};
  inTheWay();
  return drawn_;
}

bool AssistUi::blockedAt(double x, double z) const {
  if (!host.editor) return false;
  const Editor& ed = *host.editor;
  if (!ed.selected || !ed.others.empty() || ed.selected->kind != "object" || !ed.selected->editable() || ed.selected->record.at("on").isObject()) return false;
  // (asked every picture while the finger moves: worked out anew when it went a decimetre)
  const std::string key = ed.selected->ref.p + "|" + ed.selected->tile + "|" + std::to_string(ed.selected->ed) + "|" + std::to_string(std::lround(x * 10)) + "|" + std::to_string(std::lround(z * 10)) + "|" +
                          std::to_string(ed.session.cursor);
  if (key == askedFor_) return asked_;
  askedFor_ = key;
  Json rec = ed.selected->record;
  rec.set("x", Json(x));
  rec.set("z", Json(z));
  rec.object.erase("y");
  asked_ = tooNear(ed, ed.selected->kind, rec, ed.selected->ref, assistOf(ed)).any();
  return asked_;
}

void AssistUi::extra(const dom::El& into, const Thing& thing) {
  if (!host.editor || thing.kind != "object" || !thing.editable()) return;
  const InTheWay& way = inTheWay();
  if (!way.any()) return;
  const dom::El box = el("div", "ed-pos ed-assist-near");
  box.dataset("box", "near");
  const double n = static_cast<double>(way.things.size());
  box.append(el("p", "ed-warn", way.things.empty() ? t("ed.p26.assist.nearWall") : t("ed.p26.assist.near", {{"n", n}})));
  const dom::El go = iconButton("ed-wide", "goto", t("ed.p26.assist.next"), "", [this] {
    if (!moveToFree(*host.editor)) {
      if (host.say) host.say(t("ed.p26.assist.none"));
      again();
    }
  });
  go.dataset("act", "nextFree");
  box.append(go);
  into.append(box);
}

void AssistUi::panel(const dom::El& into) {
  if (!host.editor) return;
  Editor& ed = *host.editor;
  const AssistSettings s = assistOf(ed);
  into.append(el("h3", "", t("ed.p26.assist.title")));
  into.append(el("p", "ed-muted", t("ed.p26.assist.hint")));
  const auto tick = [&](const char* id, const char* label, bool on, std::function<void(AssistSettings&)> flip) {
    const dom::El b = iconButton(std::string("ed-wide ed-check") + (on ? " on" : ""), on ? "tickOn" : "tickOff", t(label), "", [this, flip] {
      AssistSettings now = assistOf(*host.editor);
      flip(now);
      setAssist(*host.editor, now);
      again();
    });
    b.dataset("assist", id);
    b.setAttribute("aria-pressed", on ? "true" : "false");
    into.append(b);
  };
  tick("on", "ed.p26.assist.on", s.on, [](AssistSettings& a) { a.on = !a.on; });
  const auto length = [&](const char* id, const char* label, double now, std::function<void(AssistSettings&, double)> put) {
    const dom::El row = el("div", "ed-row ed-pos-row");
    row.dataset("key", std::string("clear:") + id);
    row.append(el("label", "", t(label)));
    const dom::El ctl = el("div", "ed-ctl");
    const auto set = [this, put](double v) {
      AssistSettings a = assistOf(*host.editor);
      put(a, std::clamp(std::round(v * 100) / 100, 0.0, 50.0));
      setAssist(*host.editor, a);
      again();
    };
    const dom::El input = el("input", "ed-text ed-num");
    input.type("text");
    input.setAttribute("inputmode", "decimal");
    input.setAttribute("autocomplete", "off");
    input.setAttribute("aria-label", t(label));
    input.setAttribute("maxlength", "8");
    input.value(jsNumberText(now));
    input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
    input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
    const std::function<void()> redraw = host.redraw;
    input.onchange([input, set, redraw] {
      const double v = typedNumber(input.value());
      if (v == v) set(v);
      else if (redraw) redraw();
    });
    // (a quarter metre a step up to two metres, half a metre beyond)
    const double step = now >= 2 ? 0.5 : 0.25;
    const dom::El less = iconButton("ed-step", "", "−", t(label) + " −", [set, now] { set(now - (now > 2 ? 0.5 : 0.25)); });
    less.dataset("step", "-");
    const dom::El more = iconButton("ed-step", "", "+", t(label) + " +", [set, now, step] { set(now + step); });
    more.dataset("step", "+");
    ctl.append(less, input, el("span", "ed-unit", "m"), more);
    row.append(ctl);
    into.append(row);
  };
  length("x", "ed.p26.assist.x", s.x, [](AssistSettings& a, double v) { a.x = v; });
  length("y", "ed.p26.assist.y", s.y, [](AssistSettings& a, double v) { a.y = v; });
  length("z", "ed.p26.assist.z", s.z, [](AssistSettings& a, double v) { a.z = v; });
  tick("walls", "ed.p26.assist.walls", s.walls, [](AssistSettings& a) { a.walls = !a.walls; });
  tick("stick", "ed.p26.assist.stick", s.stick, [](AssistSettings& a) { a.stick = !a.stick; });
  tick("blank", "ed.p26.assist.blank", s.blank, [](AssistSettings& a) { a.blank = !a.blank; });
  into.append(el("small", "ed-muted", t("ed.p26.assist.free")));
}

}  // namespace fs::ed
