// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/areas.h"

#include <cmath>

#include "core/js.h"
#include "editor/schema.h"
#include "editor/tools/area.h"
#include "ui/editor/icons.h"
#include "world/types.h"

namespace fs::ed {

namespace {

using dom::el;

std::vector<double> outlineOf(const Thing& area) {
  std::vector<double> out;
  if (area.record.at("p").isArray())
    for (const Json& v : area.record.at("p").array) out.push_back(v.asNum());
  return out;
}

}  // namespace

AreasPanel::AreasPanel(AreasHost host_) : host(std::move(host_)) {}

std::string AreasPanel::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void AreasPanel::again() {
  if (host.redraw) host.redraw();
}

void AreasPanel::begin() {
  drawing = true;
  points.clear();
  message.clear();
  host.editor->select(std::nullopt);
  again();
}

void AreasPanel::cancel() {
  drawing = false;
  points.clear();
  again();
}

void AreasPanel::undoCorner() {
  if (points.size() >= 2) points.resize(points.size() - 2);
  again();
}

bool AreasPanel::tapped(double x, double, double z) {
  if (!drawing) return false;
  // (a tap on the corner before is no new corner)
  const size_t n = points.size();
  if (n >= 2 && std::hypot(points[n - 2] - x, points[n - 1] - z) < 0.5) return true;
  points.push_back(std::round(x * 100) / 100);
  points.push_back(std::round(z * 100) / 100);
  again();
  return true;
}

bool AreasPanel::finish() {
  if (!drawing) return false;
  if (!outlineOk(points)) {
    message = t("ed.area.need");
    again();
    return false;
  }
  const std::vector<double> outline = points;
  drawing = false;
  points.clear();
  message.clear();
  // (it begins as an area without a rule: the inspector, which opens with it, is where its rules are given)
  const bool made = host.editor->addArea(outline, Json::makeObject());
  again();
  return made;
}

void AreasPanel::toolBar(const dom::El& into) {
  if (!drawing) return;
  into.append(el("span", "ed-tool-words", message.empty() ? t("ed.area.hint") : message));
  const dom::El back = iconButton("ed-tool-back", "undo", "", t("ed.area.undoCorner"), [this] { undoCorner(); });
  back.disabled(points.empty());
  const dom::El done = iconButton("ed-done ed-tool-finish", "check", t("ed.area.finish"), "", [this] { finish(); });
  done.disabled(points.size() < 6);
  into.append(back, done, iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancel(); }));
}

void AreasPanel::panel(const dom::El& into) {
  into.append(el("h3", "", t("ed.area.title")));
  into.append(iconButton("ed-wide ed-check ed-area-new", "area", t("ed.area.new"), "", [this] { begin(); }));
  const std::vector<patch::AreaRule> areas = host.editor->areas();
  if (areas.empty()) into.append(el("p", "ed-muted", t("ed.area.none")));
  const std::string selected = host.editor->selected && host.editor->selected->kind == "area" ? host.editor->selected->ref.p : std::string();
  for (size_t i = areas.size(); i-- > 0;) {
    const patch::AreaRule& a = areas[i];
    if (a.p.empty()) continue;
    const std::string p = a.p;
    double x = 0, z = 0;
    patch::ringMiddle(a.ring, x, z);
    const std::string numbers = areaNumbers(a.rule);
    const std::string words = t("ed.kind.area") + (numbers.empty() ? "" : " · " + numbers) + " · " + t("ed.area.size", {{"n", std::round(patch::ringArea(a.ring))}});
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-area-item") + (p == selected ? " on" : ""), "goto", words, "", [this, p, x, z] {
      if (host.goTo) host.goTo(x, z);
      host.editor->selectArea(p);
    });
    b.dataset("area", p);
    into.append(b);
  }
}

void AreasPanel::inspector(const dom::El& into, const Thing& area) {
  Editor& ed = *host.editor;
  const Json& rule = area.record.at("rule");
  const std::vector<double> outline = outlineOf(area);
  const World* world = ed.world().world;
  into.append(el("p", "ed-muted ed-area-facts",
                 t("ed.area.size", {{"n", std::round(patch::ringArea(outline))}}) + " · " + t("ed.area.roads", {{"n", static_cast<double>(world ? roadsIn(*world, outline).size() : 0)}})));
  if (!message.empty()) into.append(el("p", "ed-message", message));
  // a row of choices for one rule: each a value, or "nothing said" (null)
  struct Choice {
    Json value;
    std::string words;
  };
  const auto row = [&](const std::string& name, const std::string& label, const std::vector<Choice>& choices) {
    const dom::El r = el("div", "ed-row ed-area-rule");
    r.dataset("rule", name);
    r.append(el("label", "", label));
    const dom::El set = el("div", "ed-choices");
    const Json& now = rule.at(name);
    for (const Choice& c : choices) {
      const bool is = patch::sameValue(now, c.value);
      const Json value = c.value;
      const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), "", c.words, "", [this, name, value] {
        message.clear();
        host.editor->setAreaRule(name, value);
      });
      b.setAttribute("aria-pressed", is ? "true" : "false");
      set.append(b);
    }
    r.append(set);
    into.append(r);
  };
  row("zone", t("ed.prop.zone"), {{Json(), t("ed.none")}, {Json(30), "30"}, {Json(20), "20"}, {Json(10), "10"}, {Json(7), t("ed.zone.walk")}, {Json(5), "5"}});
  row("urban", t("ed.area.urban"), {{Json(), t("ed.area.asMap")}, {Json(true), t("ed.area.yes")}, {Json(false), t("ed.area.no")}});
  row("lit", t("ed.area.lit"), {{Json(), t("ed.area.asMap")}, {Json(true), t("ed.area.yes")}, {Json(false), t("ed.area.no")}});
  row("traffic", t("ed.area.traffic"), {{Json(), t("ed.area.asSet")}, {Json(0), t("ed.area.amount.none")}, {Json(0.5), t("ed.area.amount.less")}, {Json(2), t("ed.area.amount.more")}});
  row("people", t("ed.area.people"), {{Json(), t("ed.area.asSet")}, {Json(0), t("ed.area.amount.none")}, {Json(0.5), t("ed.area.amount.less")}, {Json(2), t("ed.area.amount.more")}});
  row("roadworks", t("ed.prop.works"), {{Json(), t("ed.sig.out.usual")}, {Json(0), t("ed.sig.out.never")}, {Json(5), t("ed.sig.out.more")}});
  row("out", t("ed.area.out"), {{Json(), t("ed.sig.out.usual")}, {Json(0), t("ed.sig.out.never")}, {Json(4), t("ed.sig.out.more")}, {Json(20), t("ed.sig.out.often")}});
  // who may not use the roads of the area: one switch per kind (the roads' own NoUse bits, world/types.h)
  {
    const int now = rule.at("no").isNumber() ? static_cast<int>(rule.at("no").number) : 0;
    const dom::El set = el("div", "ed-choices ed-area-no");
    const std::pair<int, const char*> KINDS[] = {{NO_PEDESTRIAN, "ed.prop.noPedestrian"}, {NO_ALL, "ed.prop.closed"}, {NO_MOTOR, "ed.prop.noMotor"}, {NO_HGV, "ed.prop.noHgv"}, {NO_BUS, "ed.prop.noBus"}, {NO_BICYCLE, "ed.prop.noBicycle"}};
    for (const auto& [bit, key] : KINDS) {
      const bool is = (now & bit) != 0;
      const int to = is ? (now & ~bit) : (now | bit);
      const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), is ? "check" : "", t(key), "", [this, to] {
        message.clear();
        host.editor->setAreaRule("no", to == 0 ? Json() : Json(to));
      });
      b.dataset("no", std::to_string(bit));
      b.setAttribute("role", "switch");
      b.setAttribute("aria-checked", is ? "true" : "false");
      set.append(b);
    }
    into.append(set);
  }
  {
    const bool is = rule.at("trees").isNumber() && rule.at("trees").number == 0;
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-area-trees") + (is ? " on" : ""), is ? "check" : "", t("ed.area.noTrees"), "", [this, is] {
      message.clear();
      host.editor->setAreaRule("trees", is ? Json() : Json(0));
    });
    b.setAttribute("role", "switch");
    b.setAttribute("aria-checked", is ? "true" : "false");
    into.append(b);
  }
  const dom::El acts = el("div", "ed-actions");
  const dom::El signs = iconButton("ed-wide ed-area-signs", "add", t("ed.area.signs"), "", [this] {
    const int n = host.editor->placeZoneSigns();
    message = n > 0 ? t("ed.area.signsPut", {{"n", static_cast<double>(n)}}) : t("ed.area.signsNone");
    // (the inspector is drawn anew with the message: the selection is the same)
    host.editor->select(host.editor->selected);
  });
  signs.disabled(!(rule.at("zone").isNumber() && rule.at("zone").number > 0));
  acts.append(signs, iconButton("ed-wide ed-danger ed-area-delete", "delete", t("ed.delete"), "", [this] {
                message.clear();
                host.editor->removeArea();
              }));
  into.append(acts);
}

std::vector<ShellOutline> AreasPanel::outlines() const {
  std::vector<ShellOutline> out;
  const Editor& ed = *host.editor;
  const std::string selected = ed.selected && ed.selected->kind == "area" ? ed.selected->ref.p : std::string();
  // (asked every picture: the list is made anew only when the patches changed)
  if (ed.host().patches) cache.sync(*ed.host().patches);
  for (const patch::AreaRule& a : cache.list) {
    ShellOutline o;
    o.xz = a.ring;
    o.closed = true;
    o.active = !a.p.empty() && a.p == selected;
    out.push_back(std::move(o));
  }
  if (drawing && !points.empty()) {
    ShellOutline o;
    o.xz = points;
    o.closed = points.size() >= 6;
    o.active = true;
    o.corners = true;
    out.push_back(std::move(o));
  }
  return out;
}

}  // namespace fs::ed
