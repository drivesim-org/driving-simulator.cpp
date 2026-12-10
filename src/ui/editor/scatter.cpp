// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/scatter.h"

#include <algorithm>
#include <cmath>

#include "editor/tools/garage.h"
#include "editor/tools/polyhaven.h"  // (2.6.x lane editor)
#include "platform/json.h"
#include "ui/editor/icons.h"
#include "world/assets.h"

namespace fs::ed {

namespace {

using dom::el;

std::string metres(double v) { return jsNumberText(std::round(v * 100) / 100) + " m"; }

}  // namespace

ScatterUi::ScatterUi(ScatterHost h) : host(std::move(h)) {}

ScatterChoice ScatterUi::choice() const {
  ScatterChoice c = scatterChoice(*host.editor);
  std::erase_if(c.models, [](const std::pair<std::string, int>& m) {
    const patch::AssetMeta* meta = patch::Assets::get().meta(m.first);
    return !meta || meta->kind != "model";
  });
  return c;
}

void ScatterUi::put(const ScatterChoice& c) const {
  setScatterChoice(*host.editor, c);
  again();
}

void ScatterUi::garageButton(const dom::El& into, const Thing& garage) {
  const ScatterChoice c = choice();
  const dom::El fill = iconButton("ed-wide", "fill", t("ed.g26.fill.garage", {{"n", static_cast<double>(c.count)}}), "", [this, garage] {
    const ScatterChoice now = choice();
    if (now.models.empty()) {
      say(t("ed.g26.fill.noSet"));
      if (host.openPanel) host.openPanel("scatter");
      return;
    }
    const int n = fillGarage(*host.editor, garage, now);
    say(n > 0 ? t("ed.g26.fill.done", {{"n", static_cast<double>(n)}}) : t("ed.g26.fill.none"));
    if (n <= 0) again();
  });
  fill.dataset("act", "fillGarage");
  into.append(fill);
}

// --- 2.6.x lane editor: a Poly Haven category as the set ---
Task<void> ScatterUi::loadCategories() {
  const std::weak_ptr<bool> alive = alive_;
  categoryBusy = true;
  categoriesWhy.clear();
  again();
  std::vector<std::pair<std::string, int>> got = co_await polyCategories("models");
  if (alive.expired()) co_return;
  categoryBusy = false;
  // (the largest first, at most 24 – each a tap)
  if (got.size() > 24) got.resize(24);
  categories = std::move(got);
  if (categories.empty()) categoriesWhy = "ed.ph.offline";
  again();
}

Task<bool> ScatterUi::useCategory(std::string category) {
  const std::weak_ptr<bool> alive = alive_;
  if (categoryBusy) co_return false;
  categoryBusy = true;
  categoryStatus = t("ed.e26.fill.fetching", {{"i", 0.0}, {"n", 0.0}, {"name", category}});
  again();
  const auto progress = [this, alive](size_t i, size_t n, const std::string& name) {
    if (alive.expired()) return;
    categoryStatus = t("ed.e26.fill.fetching", {{"i", static_cast<double>(i)}, {"n", static_cast<double>(n)}, {"name", name}});
    again();
  };
  std::vector<std::string> ids;
  if (host.category) ids = co_await host.category(category, progress);
  else ids = co_await polyCategoryModels(category, host.phone && host.phone(), progress);
  if (alive.expired()) co_return false;
  categoryBusy = false;
  if (ids.empty()) {
    categoryStatus = t("ed.e26.fill.none", {{"name", category}});
    again();
    co_return false;
  }
  ScatterChoice now = choice();
  now.models.clear();
  for (const std::string& id : ids) now.models.emplace_back(id, 1);
  put(now);
  categoryStatus = t("ed.e26.fill.taken", {{"n", static_cast<double>(ids.size())}, {"name", category}});
  again();
  co_return true;
}
// --- 2.6.x lane editor: end ---

void ScatterUi::panel(const dom::El& into) {
  if (!host.editor) return;
  Editor& ed = *host.editor;
  const ScatterChoice c = choice();
  into.append(el("h3", "", t("ed.g26.fill.title")));
  into.append(el("p", "ed-muted", t("ed.g26.fill.hint")));
  // --- the set ---
  const std::vector<std::string> all = libraryModels(), poly = libraryModels(true);
  into.append(el("h4", "", t("ed.g26.fill.set", {{"n", static_cast<double>(c.models.size())}})));
  {
    const dom::El set = el("div", "ed-row ed-choices");
    set.dataset("key", "set");
    const auto take = [this](const std::vector<std::string>& ids) {
      ScatterChoice now = choice();
      // (those chosen already keep their weights)
      std::vector<std::pair<std::string, int>> next;
      for (const std::string& id : ids) {
        const auto had = std::find_if(now.models.begin(), now.models.end(), [&](const auto& m) { return m.first == id; });
        next.emplace_back(id, had != now.models.end() ? had->second : 1);
      }
      now.models = std::move(next);
      put(now);
    };
    const dom::El every = iconButton("ed-choice", "", t("ed.g26.fill.all", {{"n", static_cast<double>(all.size())}}), "", [take, all] { take(all); });
    every.dataset("value", "all");
    const dom::El ph = iconButton("ed-choice", "", t("ed.g26.fill.polyhaven", {{"n", static_cast<double>(poly.size())}}), "", [take, poly] { take(poly); });
    ph.dataset("value", "polyhaven");
    const dom::El none = iconButton("ed-choice", "", t("ed.g26.fill.clear"), "", [take] { take({}); });
    none.dataset("value", "none");
    set.append(every, ph, none);
    into.append(set);
  }
  if (all.empty()) into.append(el("p", "ed-warn", t("ed.g26.fill.noModels")));
  {
    const dom::El list = el("div", "ed-list ed-scatter-set");
    for (const std::string& id : all) {
      const patch::AssetMeta* m = patch::Assets::get().meta(id);
      if (!m) continue;
      const auto had = std::find_if(c.models.begin(), c.models.end(), [&](const auto& x) { return x.first == id; });
      const bool on = had != c.models.end();
      const int weight = on ? had->second : 1;
      const dom::El row = el("div", "ed-hidden-row ed-scatter-row");
      row.dataset("model", id);
      const dom::El tick = iconButton(std::string("ed-wide ed-list-row ed-check") + (on ? " on" : ""), on ? "tickOn" : "tickOff", m->name, "", [this, id, on] {
        ScatterChoice now = choice();
        if (on) std::erase_if(now.models, [&](const auto& x) { return x.first == id; });
        else now.models.emplace_back(id, 1);
        put(now);
      });
      tick.dataset("act", "model");
      tick.setAttribute("aria-pressed", on ? "true" : "false");
      row.append(tick);
      if (on) {
        // how often it is drawn against the others
        const auto by = [this, id](int d) {
          ScatterChoice now = choice();
          for (auto& x : now.models)
            if (x.first == id) x.second = std::clamp(x.second + d, 1, 9);
          put(now);
        };
        const dom::El less = iconButton("ed-step", "", "−", t("ed.g26.fill.rarer"), [by] { by(-1); });
        less.dataset("step", "-");
        const dom::El more = iconButton("ed-step", "", "+", t("ed.g26.fill.oftener"), [by] { by(1); });
        more.dataset("step", "+");
        row.append(less, el("output", "", "×" + std::to_string(weight)), more);
      }
      list.append(row);
    }
    into.append(list);
  }
  {
    const dom::El more = iconButton("ed-wide", "asset", t("ed.g26.fill.getMore"), "", [this] {
      if (host.openPanel) host.openPanel("assets");
    });
    more.dataset("act", "scatterAssets");
    into.append(more);
  }
  // --- 2.6.x lane editor: a Poly Haven category as the set – a tap fetches its models and makes them the set ---
  {
    into.append(el("h4", "", t("ed.e26.fill.category")));
    if (!categoryStatus.empty()) into.append(el("p", "ed-muted ed-scatter-catstatus", categoryStatus));
    if (categories.empty()) {
      const dom::El load = iconButton("ed-wide", "download", t(categoriesWhy.empty() ? "ed.e26.fill.categories" : categoriesWhy), "", [this] { loadCategories().detach(); });
      load.dataset("act", "scatterCategories");
      load.disabled(categoryBusy);
      into.append(load);
    } else {
      const dom::El row = el("div", "ed-actions ed-wrap ed-scatter-cats");
      for (const auto& [name, count] : categories) {
        const std::string cat = name;
        const dom::El b = iconButton("ed-choice", "", name + " · " + std::to_string(count), "", [this, cat] { useCategory(cat).detach(); });
        b.dataset("category", cat);
        b.disabled(categoryBusy);
        row.append(b);
      }
      into.append(row);
    }
  }
  // --- 2.6.x lane editor: end ---
  // --- how ---
  const auto stepper = [&](const char* key, const std::string& label, const std::string& value, std::function<void(ScatterChoice&, int)> change) {
    const dom::El r = el("div", "ed-row");
    r.dataset("key", key);
    r.append(el("label", "", label));
    const dom::El ctl = el("div", "ed-ctl");
    const auto by = [this, change](int d) {
      ScatterChoice now = choice();
      change(now, d);
      put(now);
    };
    const dom::El less = iconButton("ed-step", "", "−", label + " −", [by] { by(-1); });
    less.dataset("step", "-");
    const dom::El more = iconButton("ed-step", "", "+", label + " +", [by] { by(1); });
    more.dataset("step", "+");
    ctl.append(less, el("output", "", value), more);
    r.append(ctl);
    into.append(r);
  };
  stepper("count", t("ed.g26.fill.count"), std::to_string(c.count), [](ScatterChoice& s, int d) {
    const int step = s.count + (d < 0 ? -1 : 0) >= 100 ? 25 : s.count + (d < 0 ? -1 : 0) >= 20 ? 10 : s.count + (d < 0 ? -1 : 0) >= 10 ? 5 : 1;
    s.count = std::clamp(s.count + d * step, 1, patch::FILL_MAX);
  });
  {
    const dom::El r = el("div", "ed-row");
    r.dataset("key", "on");
    r.append(el("label", "", t("ed.g26.fill.on")));
    const dom::El set = el("div", "ed-choices");
    for (const char* on : {"floor", "stack", "tops"}) {
      const std::string id = on;
      const dom::El b = iconButton(std::string("ed-choice") + (c.on == id ? " on" : ""), "", t("ed.g26.fill.on." + id), "", [this, id] {
        ScatterChoice now = choice();
        now.on = id;
        put(now);
      });
      b.dataset("value", id);
      set.append(b);
    }
    r.append(set);
    into.append(r);
  }
  stepper("turn", t("ed.g26.fill.turn"), c.turn >= 360 ? t("ed.g26.fill.anyWay") : jsNumberText(c.turn) + "°", [](ScatterChoice& s, int d) { s.turn = std::clamp(s.turn + 45 * d, 0.0, 360.0); });
  stepper("tilt", t("ed.g26.fill.tilt"), jsNumberText(c.tilt) + "°", [](ScatterChoice& s, int d) { s.tilt = std::clamp(s.tilt + 5 * d, 0.0, 90.0); });
  stepper("sizeFrom", t("ed.g26.fill.sizeFrom"), "×" + jsNumberText(std::round(c.sizeFrom * 100) / 100), [](ScatterChoice& s, int d) {
    s.sizeFrom = std::clamp(std::round((s.sizeFrom + 0.1 * d) * 10) / 10, 0.1, 10.0);
    s.sizeTo = std::max(s.sizeTo, s.sizeFrom);
  });
  stepper("sizeTo", t("ed.g26.fill.sizeTo"), "×" + jsNumberText(std::round(c.sizeTo * 100) / 100), [](ScatterChoice& s, int d) {
    s.sizeTo = std::clamp(std::round((s.sizeTo + 0.1 * d) * 10) / 10, 0.1, 10.0);
    s.sizeFrom = std::min(s.sizeFrom, s.sizeTo);
  });
  stepper("gap", t("ed.g26.fill.gap"), metres(c.gap), [](ScatterChoice& s, int d) { s.gap = std::clamp(std::round((s.gap + 0.05 * d) * 100) / 100, 0.0, 5.0); });
  {
    const dom::El roll = iconButton("ed-wide", "repeat", t("ed.g26.fill.seed", {{"n", static_cast<double>(c.seed % 1000)}}), "", [this] {
      ScatterChoice now = choice();
      now.seed = now.seed * 1664525u + 1013904223u;
      if (!now.seed) now.seed = 1;
      put(now);
    });
    roll.dataset("act", "scatterSeed");
    into.append(roll);
  }
  // --- where ---
  if (ed.selected && ed.others.empty() && garageThing(*ed.selected) && garageOf(*ed.selected).body) garageButton(into, *ed.selected);
  else into.append(el("small", "ed-muted", t("ed.g26.fill.where")));
}

void ScatterUi::areaTool(const dom::El& into) {
  if (!host.editor) return;
  const ScatterChoice c = choice();
  const dom::El box = el("div", "ed-box ed-scatter-area");
  box.dataset("box", "scatter");
  box.append(el("p", c.models.empty() ? "ed-warn" : "ed-muted", c.models.empty() ? t("ed.g26.fill.noSet") : t("ed.g26.fill.summary", {{"n", static_cast<double>(c.count)}, {"m", static_cast<double>(c.models.size())}})));
  const dom::El open = iconButton("ed-wide", "edit", t("ed.g26.fill.choose"), "", [this] {
    if (host.openPanel) host.openPanel("scatter");
  });
  open.dataset("act", "scatterPanel");
  box.append(open);
  into.append(box);
}

bool ScatterUi::fillOutline(const std::vector<double>& outline) {
  if (!host.editor) return false;
  const ScatterChoice c = choice();
  if (c.models.empty()) {
    say(t("ed.g26.fill.noSet"));
    return false;
  }
  const int n = scatter(*host.editor, c, outline);
  say(n > 0 ? t("ed.g26.fill.done", {{"n", static_cast<double>(n)}}) : t("ed.g26.fill.none"));
  return n > 0;
}

void ScatterUi::extra(const dom::El& into, const Thing& thing) {
  if (!host.editor || thing.kind != "object" || !thing.editable()) return;
  if (garageThing(thing)) {
    if (!garageOf(thing).body) return;
    const dom::El box = el("div", "ed-box ed-scatter");
    box.dataset("box", "fillGarage");
    garageButton(box, thing);
    const dom::El set = iconButton("ed-wide", "edit", t("ed.g26.fill.choose"), "", [this] {
      if (host.openPanel) host.openPanel("scatter");
    });
    set.dataset("act", "scatterPanel");
    box.append(set);
    into.append(box);
    return;
  }
  const std::string fill = fillOf(thing);
  if (fill.empty()) return;
  const dom::El box = el("div", "ed-box ed-scatter");
  box.dataset("box", "filling");
  const size_t n = fillThings(*host.editor, fill).size();
  box.append(el("p", "ed-muted", t("ed.g26.fill.oneOf", {{"n", static_cast<double>(n)}})));
  if (!fillOpOf(*host.editor, fill)) {
    into.append(box);
    return;
  }
  const dom::El roll = iconButton("ed-wide", "repeat", t("ed.g26.fill.reroll"), "", [this, fill] {
    const int now = rerollFill(*host.editor, fill);
    say(now > 0 ? t("ed.g26.fill.done", {{"n", static_cast<double>(now)}}) : t("ed.g26.fill.none"));
    if (now <= 0) again();
  });
  roll.dataset("act", "fillReroll");
  const dom::El single = iconButton("ed-wide", "cut", t("ed.g26.fill.single"), "", [this, fill] {
    if (!splitFill(*host.editor, fill)) again();
  });
  single.dataset("act", "fillSingle");
  const dom::El gone = iconButton("ed-wide ed-danger", "delete", t("ed.g26.fill.remove"), "", [this, fill] {
    if (!removeFill(*host.editor, fill)) again();
  });
  gone.dataset("act", "fillRemove");
  box.append(roll, single, gone);
  into.append(box);
}

}  // namespace fs::ed
