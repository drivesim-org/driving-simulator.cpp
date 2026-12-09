// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/dimensions.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "core/js.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "ui/editor/icons.h"
#include "ui/editor/texts.h"

namespace fs::ed {

namespace {

using dom::el;

double cm(double v) { return std::round(v * 100) / 100; }

}  // namespace

DimensionsUi::DimensionsUi(DimensionsHost h) : host(std::move(h)) {
  if (const std::optional<std::string> kept = plat::localStorage().getItem(DIMENSIONS_KEY)) show = *kept != "0";
}

std::string DimensionsUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

const std::vector<Dimension>& DimensionsUi::now() const {
  const Editor& ed = *host.editor;
  // (found anew when another thing is selected, it moved, or a step was made)
  const std::string key = !ed.selected ? std::string()
                                       : ed.selected->kind + "|" + ed.selected->tile + "|" + std::to_string(ed.selected->ed) + "|" + jsNumberText(ed.selected->x) + "," + jsNumberText(ed.selected->z) +
                                             "|" + std::to_string(ed.session.cursor) + "|" + std::to_string(ed.session.steps.size());
  if (key != seenKey) {
    seenKey = key;
    seen = ed.selected && ed.others.empty() ? thingDimensions(ed, *ed.selected) : std::vector<Dimension>();
  }
  return seen;
}

std::string DimensionsUi::name(const Dimension& d) const {
  if (d.kind == "kerb") return d.what.empty() ? t("ed.x26.dim.kerb") : t("ed.x26.dim.kerbOf", {{"road", d.what}});
  if (d.kind == "wall") return t("ed.x26.dim.wall");
  std::string what;
  if (d.what == "sign") {
    what = t("ed.kind.sign");
  } else {
    const std::vector<std::string>& keys = textKeys();
    const std::string k = "ed.object." + d.what;
    what = std::find(keys.begin(), keys.end(), k) != keys.end() ? t(k) : t("ed.find.thing");
  }
  return t("ed.x26.dim.thing", {{"what", what}});
}

void DimensionsUi::extra(const dom::El& into, const Thing& thing) {
  Editor& ed = *host.editor;
  if (!dimensionKind(thing.kind) || !ed.selected || !ed.others.empty() || !thing.editable()) return;
  const std::vector<Dimension> list = now();
  const dom::El box = el("div", "ed-dims");
  box.append(el("h4", "", t("ed.x26.dim.title")));
  if (list.empty()) box.append(el("p", "ed-muted ed-dims-none", t("ed.x26.dim.none", {{"n", DIMENSION_REACH}})));
  for (const Dimension& d : list) {
    const dom::El row = el("div", "ed-row ed-dim");
    row.dataset("dim", d.kind);
    const dom::El ctl = el("div", "ed-ctl");
    const dom::El field = el("input", "ed-text ed-num");
    field.type("number");
    field.setAttribute("inputmode", "decimal");
    field.setAttribute("step", "0.01");
    field.setAttribute("min", "0");
    field.setAttribute("max", "100");
    field.setAttribute("aria-label", name(d));
    field.value(jsNumberText(cm(d.metres)));
    field.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
    field.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
    const Dimension at = d;
    field.on("change", [this, field, at](dom::Event&) {
      // (a comma as the decimal sign is as good as a point; what is no number leaves the thing where it is)
      std::string text = field.value();
      std::replace(text.begin(), text.end(), ',', '.');
      char* end = nullptr;
      const double v = std::strtod(text.c_str(), &end);
      if (end == text.c_str() || !(v == v) || !setDimension(*host.editor, at, v)) {
        field.value(jsNumberText(cm(at.metres)));
        return;
      }
      if (host.redraw) host.redraw();
    });
    const auto step = [this, at](double by) {
      if (setDimension(*host.editor, at, at.metres + by) && host.redraw) host.redraw();
    };
    const dom::El less = iconButton("ed-step ed-dim-less", "", "−", t("ed.x26.dim.nearer"), [step] { step(-0.1); });
    less.disabled(d.metres < 0.005);
    ctl.append(less, field, el("span", "ed-unit", "m"), iconButton("ed-step ed-dim-more", "", "+", t("ed.x26.dim.further"), [step] { step(0.1); }));
    row.append(el("label", "", name(d)), ctl);
    box.append(row);
  }
  if (!list.empty()) box.append(el("small", "ed-muted", t("ed.x26.dim.hint")));
  const dom::El sw = iconButton(std::string("ed-wide ed-check ed-dims-show") + (show ? " on" : ""), show ? "check" : "", t("ed.x26.dim.show"), "", [this] {
    show = !show;
    plat::localStorage().setItem(DIMENSIONS_KEY, show ? "1" : "0");
    if (host.redraw) host.redraw();
  });
  sw.setAttribute("role", "switch");
  sw.setAttribute("aria-checked", show ? "true" : "false");
  box.append(sw);
  into.append(box);
}

std::vector<ShellOutline> DimensionsUi::outlines() const {
  std::vector<ShellOutline> out;
  if (!show) return out;
  for (const Dimension& d : now()) {
    ShellOutline o;
    o.xz = {d.x1, d.z1, d.x2, d.z2};
    o.closed = false;
    o.dashed = true;
    o.cls = "dim";
    o.label = t("ed.x26.dim.m", {{"n", cm(d.metres)}});
    out.push_back(std::move(o));
  }
  return out;
}

}  // namespace fs::ed
