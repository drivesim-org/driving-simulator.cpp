// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/rules.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "patch/worldrules.h"
#include "ui/editor/icons.h"
#include "world/types.h"

namespace fs::ed {

namespace {

using dom::el;

/** to the step of a rule (0.01 m, 0.1 m, 1 m, 10 km/h) */
double toStep(double v, double step) {
  const double scale = step < 0.05 ? 100 : step < 0.5 ? 10 : 1;
  return std::round(v * scale) / scale;
}

/** the draft's usual value: of the first class it names (a residential street if none), in town unless it says otherwise */
double usualFor(const std::string& key, const patch::RuleScope& s) { return patch::ruleUsual(key, s.cls.empty() ? RESIDENTIAL : s.cls[0], s.urban != 0); }

/** past this many roads a rule's picture is slow to make anew */
constexpr size_t MANY_ROADS = 300;

}  // namespace

const std::vector<RuleClassGroup>& ruleClassGroups() {
  static auto* groups = new std::vector<RuleClassGroup>{
      {"motorway", {MOTORWAY, MOTORWAY_LINK}}, {"trunk", {TRUNK, TRUNK_LINK}}, {"primary", {PRIMARY, PRIMARY_LINK}}, {"secondary", {SECONDARY, SECONDARY_LINK}},
      {"tertiary", {TERTIARY, TERTIARY_LINK}}, {"unclassified", {UNCLASSIFIED}},  {"residential", {RESIDENTIAL}},   {"living", {LIVING_STREET}},
      {"service", {SERVICE}},                  {"track", {TRACK}},
  };
  return *groups;
}

std::string ruleValueText(const std::string& key, double v, const std::function<std::string(const std::string&, const TrParams&)>& t) {
  const patch::RuleDef* def = patch::ruleDef(key);
  const double shown = toStep(v, def ? def->step : 1);
  if (key == "limit") return shown <= 0 ? t("ed.rules.noLimit", {}) : t("ed.rules.kmh", {{"n", shown}});
  if (key == "traffic" || key == "gen.woodEdge") return t("ed.x26.rules.percent", {{"n", std::round(shown * 100)}});  // (2.6 lane x: a share of the setting; 2.6.x roads: of the map's trees)
  return t("ed.rules.m", {{"n", shown}});
}

RulesUi::RulesUi(RulesHost host_) : host(std::move(host_)) {}

std::string RulesUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void RulesUi::again() {
  if (host.redraw) host.redraw();
}

void RulesUi::preview() {
  places = draftKey.empty() ? std::vector<patch::RulePlace>() : host.editor->rulePreview(draftKey, draftValue, draftScope);
}

void RulesUi::begin(const std::string& key) {
  if (!patch::ruleDef(key)) return;
  draftKey = key;
  draftScope = patch::RuleScope();
  draftValue = usualFor(key, draftScope);
  preview();
  again();
}

void RulesUi::cancel() {
  draftKey.clear();
  places.clear();
  again();
}

void RulesUi::step(int by) {
  const patch::RuleDef* def = patch::ruleDef(draftKey);
  if (!def) return;
  draftValue = toStep(std::clamp(draftValue + by * def->step, def->min, def->max), def->step);
  preview();
  again();
}

void RulesUi::setUrban(int urban) {
  draftScope.urban = urban;
  preview();
  again();
}

void RulesUi::toggleClass(const std::string& group) {
  for (const RuleClassGroup& g : ruleClassGroups()) {
    if (group != g.name) continue;
    const bool on = std::find(draftScope.cls.begin(), draftScope.cls.end(), g.cls[0]) != draftScope.cls.end();
    for (int c : g.cls) {
      const auto it = std::find(draftScope.cls.begin(), draftScope.cls.end(), c);
      if (on && it != draftScope.cls.end()) draftScope.cls.erase(it);
      if (!on && it == draftScope.cls.end()) draftScope.cls.push_back(c);
    }
  }
  std::sort(draftScope.cls.begin(), draftScope.cls.end());
  preview();
  again();
}

void RulesUi::setArea(const std::string& p) {
  draftScope.area = p;
  draftScope.ring.clear();
  preview();
  again();
}

bool RulesUi::apply() {
  if (draftKey.empty()) return false;
  if (!host.editor->addRule(draftKey, draftValue, draftScope)) return false;
  draftKey.clear();
  places.clear();
  again();
  return true;
}

std::string RulesUi::scopeText(const patch::RuleScope& s) const {
  std::vector<std::string> parts;
  if (s.urban == 1) parts.push_back(t("ed.rules.inTown"));
  if (s.urban == 0) parts.push_back(t("ed.rules.outTown"));
  for (const RuleClassGroup& g : ruleClassGroups())
    if (std::find(s.cls.begin(), s.cls.end(), g.cls[0]) != s.cls.end()) parts.push_back(t(std::string("ed.rules.cls.") + g.name));
  if (!s.area.empty()) {
    const std::vector<patch::AreaRule> areas = host.editor->areas();
    int n = 0;
    for (size_t i = 0; i < areas.size(); i++)
      if (areas[i].p == s.area) n = static_cast<int>(i) + 1;
    parts.push_back(t("ed.rules.area", {{"n", n}}));
  }
  if (parts.empty()) return t("ed.rules.everywhere");
  std::string out;
  for (const std::string& p : parts) out += (out.empty() ? "" : " · ") + p;
  return out;
}

void RulesUi::panel(const dom::El& into) {
  Editor& ed = *host.editor;
  const auto tt = [this](const std::string& key, const TrParams& params) { return t(key, params); };
  into.append(el("h3", "", t("ed.rules.title")));
  into.append(el("p", "ed-muted ed-rules-intro", t("ed.rules.intro")));
  // (what a rule reaches is made anew a piece of the map at a time, near the viewer first – Editor::regenRules)
  if (const auto [done, all] = ed.ruleProgress(); all > 0)
    into.append(el("p", "ed-message ed-rules-progress", t("ed.rules.progress", {{"n", static_cast<double>(done)}, {"m", static_cast<double>(all)}})));
  if (const size_t later = ed.picturesLater(); later > 0)
    into.append(el("p", "ed-muted ed-rules-later", t("ed.rules.later", {{"n", static_cast<double>(later)}})));
  const patch::WorldRules& rules = ed.worldRules();
  for (const patch::RuleDef& def : patch::ruleDefs()) {
    const std::string key = def.key;
    const dom::El card = el("div", "ed-card ed-rule");
    card.dataset("rule", key);
    card.append(el("h4", "", t("ed.rules.k." + key)));
    card.append(el("p", "ed-muted", t("ed.rules.hint." + key)));
    // the rules in force of this kind, in their order (the later wins)
    for (const patch::WorldRule& r : rules.list) {
      if (r.key != key) continue;
      const std::string p = r.p;
      const double v = r.v, step = def.step;
      const dom::El row = el("div", "ed-row ed-rule-item");
      row.dataset("p", p);
      row.append(el("span", "ed-words", ruleValueText(key, v, tt) + " · " + scopeText(r.in)));
      const dom::El ctl = el("div", "ed-choices");
      if (!p.empty() && r.mine) {
        const dom::El less = iconButton("ed-step ed-rule-less", "", "−", t("ed.rules.lower"), [this, p, v, step] { host.editor->setRule(p, toStep(v - step, step)); });
        const dom::El more = iconButton("ed-step ed-rule-more", "", "+", t("ed.rules.higher"), [this, p, v, step] { host.editor->setRule(p, toStep(v + step, step)); });
        less.disabled(v - step < def.min - 1e-9);
        more.disabled(v + step > def.max + 1e-9);
        ctl.append(less, more, iconButton("ed-step ed-danger ed-rule-delete", "delete", "", t("ed.delete"), [this, p] { host.editor->removeRule(p); }));
      }
      row.append(ctl);
      card.append(row);
    }
    if (draftKey != key) {
      card.append(iconButton("ed-wide ed-check ed-rule-new", "add", t("ed.rules.new"), "", [this, key] { begin(key); }));
      into.append(card);
      continue;
    }
    // --- the rule being made ---
    const dom::El draft = el("div", "ed-rule-draft");
    {
      const dom::El r = el("div", "ed-row ed-rule-value");
      r.append(el("label", "", t("ed.rules.value")));
      const dom::El ctl = el("div", "ed-choices");
      const dom::El less = iconButton("ed-step ed-rule-less", "", "−", t("ed.rules.lower"), [this] { step(-1); });
      const dom::El more = iconButton("ed-step ed-rule-more", "", "+", t("ed.rules.higher"), [this] { step(1); });
      less.disabled(draftValue - def.step < def.min - 1e-9);
      more.disabled(draftValue + def.step > def.max + 1e-9);
      ctl.append(less, el("output", "ed-rule-now", ruleValueText(key, draftValue, tt)), more);
      r.append(ctl);
      draft.append(r);
      // (the taper as an angle too: the edge of a road that loses a lane of 3.25 m, half on each side)
      if (key == "gen.taper") draft.append(el("p", "ed-muted ed-rule-angle", t("ed.rules.angle", {{"n", std::round(std::atan2(3.25 / 2, draftValue) * 180 / PI)}})));
    }
    const auto choice = [&](const dom::El& set, bool on, const std::string& words, std::function<void()> run) {
      const dom::El b = iconButton(std::string("ed-choice") + (on ? " on" : ""), on ? "check" : "", words, "", std::move(run));
      b.setAttribute("aria-pressed", on ? "true" : "false");
      set.append(b);
      return b;
    };
    {
      const dom::El r = el("div", "ed-row ed-rule-where");
      r.append(el("label", "", t("ed.rules.where")));
      const dom::El set = el("div", "ed-choices");
      choice(set, draftScope.urban < 0, t("ed.rules.everywhere"), [this] { setUrban(-1); }).dataset("urban", "-1");
      choice(set, draftScope.urban == 1, t("ed.rules.inTown"), [this] { setUrban(1); }).dataset("urban", "1");
      choice(set, draftScope.urban == 0, t("ed.rules.outTown"), [this] { setUrban(0); }).dataset("urban", "0");
      r.append(set);
      draft.append(r);
    }
    {
      const dom::El r = el("div", "ed-row ed-rule-classes");
      r.append(el("label", "", t("ed.rules.classes")));
      const dom::El set = el("div", "ed-choices");
      choice(set, draftScope.cls.empty(), t("ed.rules.allClasses"), [this] {
        draftScope.cls.clear();
        preview();
        again();
      }).dataset("cls", "");
      for (const RuleClassGroup& g : ruleClassGroups()) {
        const bool on = std::find(draftScope.cls.begin(), draftScope.cls.end(), g.cls[0]) != draftScope.cls.end();
        const std::string name = g.name;
        choice(set, on, t(std::string("ed.rules.cls.") + g.name), [this, name] { toggleClass(name); }).dataset("cls", name);
      }
      r.append(set);
      draft.append(r);
    }
    const std::vector<patch::AreaRule> areas = ed.areas();
    if (!areas.empty()) {
      const dom::El r = el("div", "ed-row ed-rule-area");
      r.append(el("label", "", t("ed.kind.area")));
      const dom::El set = el("div", "ed-choices");
      choice(set, draftScope.area.empty(), t("ed.rules.everywhere"), [this] { setArea(""); }).dataset("area", "");
      for (size_t i = 0; i < areas.size(); i++) {
        if (areas[i].p.empty()) continue;
        const std::string p = areas[i].p;
        choice(set, draftScope.area == p, t("ed.rules.area", {{"n", static_cast<double>(i + 1)}}), [this, p] { setArea(p); }).dataset("area", p);
      }
      r.append(set);
      draft.append(r);
    }
    // what it changes in the loaded part of the map – marked on the picture
    // (2.6.x roads: the wood edges' rule changes no road – the trees of the tiles as they are read)
    if (key == "gen.woodEdge") draft.append(el("p", "ed-rule-changes ed-rule-woods", t("ed.roads.rules.woodNote")));
    else draft.append(el("p", "ed-rule-changes", t("ed.rules.changes", {{"n", static_cast<double>(places.size())}})));
    if (patch::ruleDef(key)->shows && places.size() > MANY_ROADS) draft.append(el("p", "ed-message ed-rule-slow", t("ed.rules.slow")));
    if (!places.empty() && host.goTo) {
      const double gx = places[0].x, gz = places[0].z;
      draft.append(iconButton("ed-wide ed-rule-goto", "goto", t("ed.rules.show"), "", [this, gx, gz] { host.goTo(gx, gz); }));
    }
    const dom::El acts = el("div", "ed-actions");
    acts.append(iconButton("ed-wide ed-check ed-rule-apply", "check", t("ed.rules.apply"), "", [this] { apply(); }),
                iconButton("ed-wide ed-rule-cancel", "close", t("ed.cancel"), "", [this] { cancel(); }));
    draft.append(acts);
    card.append(draft);
    into.append(card);
  }
}

std::vector<ShellOutline> RulesUi::outlines() const {
  std::vector<ShellOutline> out;
  if (draftKey.empty()) return out;
  for (size_t i = 0; i < places.size() && i < 400; i++) {
    ShellOutline o;
    o.xz = {places[i].x, places[i].z};
    o.pin = true;
    o.active = true;
    o.cls = "rule";
    out.push_back(std::move(o));
  }
  return out;
}

}  // namespace fs::ed
