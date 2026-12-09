// SPDX-License-Identifier: AGPL-3.0-only
// The city buses' lines on the screen (ui/editor/buslines.h – 2.5.0, lane z).
#include "ui/editor/buslines.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

/** a row of choices (as the tracks' sheet has them – ui/editor/transit.cpp) */
template <class V>
void busChoices(const dom::El& into, const std::string& cls, const std::string& label, const std::vector<std::pair<V, std::string>>& list, const V& now, const std::function<void(const V&)>& press, bool coloured = false) {
  const dom::El r = el("div", "ed-row " + cls);
  r.append(el("label", "", label));
  const dom::El set = el("div", "ed-choices");
  for (const auto& [value, words] : list) {
    const bool is = value == now;
    const V v = value;
    const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), "", words, "", [press, v] { press(v); });
    b.setAttribute("aria-pressed", is ? "true" : "false");
    if constexpr (std::is_same_v<V, std::string>)
      if (coloured) b.style("color", value);
    set.append(b);
  }
  r.append(set);
  into.append(r);
}

const std::vector<std::string>& busColours() {
  static const auto* list = new std::vector<std::string>{"#0069b4", "#e3000f", "#00954b", "#f39200", "#8e44ad", "#8b5a2b"};
  return *list;
}

}  // namespace

BusLinesUi::BusLinesUi(BusLinesUiHost host_) : host(std::move(host_)) {}

std::string BusLinesUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void BusLinesUi::again() {
  if (host.redraw) host.redraw();
}

BusLineEditor* BusLinesUi::buses() const { return host.buses ? host.buses() : nullptr; }

void BusLinesUi::begin(const std::string& what) {
  tool = what;
  picked.clear();
  message.clear();
  again();
}

void BusLinesUi::cancel() {
  tool.clear();
  picked.clear();
  message.clear();
  lineFor = -1;
  again();
}

bool BusLinesUi::finish() {
  BusLineEditor* be = buses();
  if (!be || tool != "busline") return false;
  std::string why;
  if (!be->addLine(picked, "", colour, every, back, &why)) {
    message = why == "way" ? t("ed.bus.noWay") : t("ed.bus.needStops");
    again();
    return false;
  }
  tool.clear();
  picked.clear();
  message.clear();
  again();
  return true;
}

bool BusLinesUi::tapped(double x, double, double z) {
  if (tool.empty()) return false;
  BusLineEditor* be = buses();
  if (!be) return false;
  int place = be->stopNear(x, z, std::max(25.0, host.reach ? host.reach() * 3 : 25));
  // --- 2.6 lane n --- (no stop there: one is made with the line – then found where it was made)
  bool made = false;
  if (place < 0 && host.newStop && host.newStop(x, z)) {
    be = buses();
    place = be ? be->stopNear(x, z, 5) : -1;
    made = place >= 0;
  }
  if (!be) return true;
  // --- lane n: end ---
  if (place < 0) {
    message = t("ed.bus.noStop");
    again();
    return true;
  }
  message = made ? t("ed.n26.bus.stopMade") : "";
  if (tool == "buscall") {
    if (!be->addCall(lineFor, place)) message = be->why == "way" ? t("ed.bus.noWay") : t("ed.tr.nothing");
    else {
      tool.clear();
      lineFor = -1;
    }
  } else if (picked.empty() || picked.back() != place) {
    picked.push_back(place);
  }
  again();
  return true;
}

void BusLinesUi::toolBar(const dom::El& into) {
  if (tool.empty()) return;
  const std::string hint = tool == "buscall" ? t("ed.bus.callHint") : t("ed.bus.hint", {{"n", static_cast<double>(picked.size())}});
  into.append(el("span", "ed-tool-words ed-bus-words", message.empty() ? hint : message));
  if (tool == "busline") {
    const dom::El undo = iconButton("ed-tool-back", "undo", "", t("ed.area.undoCorner"), [this] {
      if (!picked.empty()) picked.pop_back();
      message.clear();
      again();
    });
    undo.disabled(picked.empty());
    const dom::El done = iconButton("ed-done ed-tool-finish ed-bus-finish", "check", t("ed.finish"), "", [this] { finish(); });
    done.disabled(picked.size() < 2);
    into.append(undo, done);
  }
  into.append(iconButton("ed-tool-cancel ed-bus-cancel", "close", "", t("ed.cancel"), [this] { cancel(); }));
}

void BusLinesUi::headwayRows(const dom::El& into, const patch::Headway& h, const std::function<void(const patch::Headway&)>& changed) {
  std::vector<std::pair<int, std::string>> evs;
  for (const int m : {5, 10, 15, 20, 30, 60}) evs.emplace_back(m, t("ed.tr.minutes", {{"n", static_cast<double>(m)}}));
  busChoices<int>(into, "ed-bus-every", t("ed.tr.every"), evs, static_cast<int>(std::lround(h.every)), [h, changed](const int& v) {
    patch::Headway n = h;
    n.every = v;
    changed(n);
  });
  std::vector<std::pair<int, std::string>> firsts, lasts;
  for (const int hr : {5, 6, 7, 8}) firsts.emplace_back(hr * 3600, t("ed.tr.hour", {{"n", static_cast<double>(hr)}}));
  for (const int hr : {18, 20, 22, 24}) lasts.emplace_back(hr * 3600, t("ed.tr.hour", {{"n", static_cast<double>(hr)}}));
  busChoices<int>(into, "ed-bus-first", t("ed.tr.from"), firsts, static_cast<int>(std::lround(h.from)), [h, changed](const int& v) {
    patch::Headway n = h;
    n.from = v;
    changed(n);
  });
  busChoices<int>(into, "ed-bus-last", t("ed.tr.to"), lasts, static_cast<int>(std::lround(h.to)), [h, changed](const int& v) {
    patch::Headway n = h;
    n.to = v;
    changed(n);
  });
}

void BusLinesUi::panel(const dom::El& into) {
  BusLineEditor* be = buses();
  if (!be) return;
  into.append(el("h3", "ed-bus-head", t("ed.bus.title")));
  if (!message.empty() && tool.empty()) into.append(el("p", "ed-message", message));
  // ---- a new line: what it is first, then its stops
  {
    std::vector<std::pair<std::string, std::string>> cs;
    for (const std::string& c : busColours()) cs.emplace_back(c, "●");
    busChoices<std::string>(
        into, "ed-bus-colour", t("ed.tr.colour"), cs, colour,
        [this](const std::string& v) {
          colour = v;
          again();
        },
        true);
  }
  headwayRows(into, every, [this](const patch::Headway& n) {
    every = n;
    again();
  });
  busChoices<int>(into, "ed-bus-back", t("ed.tr.back"), {{1, t("ed.tr.yes")}, {0, t("ed.tr.no")}}, back ? 1 : 0, [this](const int& v) {
    back = v == 1;
    again();
  });
  into.append(iconButton("ed-wide ed-check ed-bus-new", "bus", t("ed.bus.new"), "", [this] { begin("busline"); }));
  // ---- the lines near the place looked at
  const std::array<double, 2> at = host.view ? host.view() : std::array<double, 2>{0, 0};
  const std::vector<int> near = be->linesNear(at[0], at[1], 800);
  if (near.empty()) into.append(el("p", "ed-muted ed-bus-none", t("ed.bus.none")));
  const patch::BusResult& r = be->now();
  for (int line : near) {
    const BusLineJson& l = r.lines->lines[static_cast<size_t>(line)];
    const dom::El b = iconButton("ed-wide ed-bus-line", "bus", t("ed.tr.lineOf", {{"ref", l.ref}, {"to", l.to}}), "", [this, line] {
      BusLineEditor* e = buses();
      if (!e) return;
      if (std::optional<Thing> th = e->lineThing(line)) host.editor->select(std::move(*th));
    });
    if (!l.colour.empty()) b.style("border-left", "6px solid " + l.colour);
    b.dataset("line", std::to_string(line));
    into.append(b);
  }
}

void BusLinesUi::lineInspector(const dom::El& into, const Thing& thing) {
  BusLineEditor* be = buses();
  if (!be) return;
  const patch::BusResult& r = be->now();
  const int line = patch::findBusLine(r, thing.ref);
  if (line < 0 || !r.lines) return;
  const BusLineJson& l = r.lines->lines[static_cast<size_t>(line)];
  if (!message.empty()) into.append(el("p", "ed-message", message));
  if (std::find(r.broken.begin(), r.broken.end(), line) != r.broken.end()) into.append(el("p", "ed-message ed-bus-broken", t("ed.bus.broken")));
  {
    const dom::El row = el("div", "ed-row ed-bus-ref");
    row.append(el("label", "", t("ed.tr.ref")));
    const dom::El in = el("input", "ed-text ed-bus-refIn");
    in.type("text");
    in.value(l.ref);
    in.placeholder(t("ed.tr.ref"));
    in.setAttribute("maxlength", "12");
    in.setAttribute("aria-label", t("ed.tr.ref"));
    in.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
    in.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
    in.onchange([this, in, line] {
      BusLineEditor* e = buses();
      message = e && e->setLine(line, "ref", in.value()) ? "" : t("ed.tr.nothing");
      again();
    });
    row.append(in);
    into.append(row);
  }
  {
    std::vector<std::pair<std::string, std::string>> cs;
    for (const std::string& c : busColours()) cs.emplace_back(c, "●");
    busChoices<std::string>(
        into, "ed-bus-colour", t("ed.tr.colour"), cs, l.colour,
        [this, line](const std::string& v) {
          BusLineEditor* e = buses();
          message = e && e->setLine(line, "colour", v) ? "" : t("ed.tr.nothing");
          again();
        },
        true);
  }
  into.append(el("p", "ed-park-head", t("ed.tr.stops")));
  const std::vector<patch::LineCall>& calls = r.calls[static_cast<size_t>(line)];
  const dom::El list = el("div", "ed-bus-calls");
  for (size_t k = 0; k < calls.size(); k++) {
    const int kk = static_cast<int>(k);
    const dom::El row = el("div", "ed-row ed-bus-call");
    row.append(el("span", "", std::to_string(k + 1) + ". " + (calls[k].name.empty() ? t("ed.kind.stop") : calls[k].name)));
    if (calls.size() > 2)
      row.append(iconButton("ed-small ed-bus-remove", "delete", "", t("ed.tr.remove"), [this, line, kk] {
        BusLineEditor* e = buses();
        message = e && e->removeCall(line, kk) ? "" : e && e->why == "way" ? t("ed.bus.noWay") : t("ed.tr.nothing");
        again();
      }));
    list.append(row);
  }
  into.append(list);
  into.append(iconButton("ed-wide ed-bus-addCall", "add", t("ed.tr.addCall"), "", [this, line] {
    lineFor = line;
    begin("buscall");
  }));
  const std::vector<patch::Headway>& h = r.headways[static_cast<size_t>(line)];
  into.append(el("p", "ed-park-head", t("ed.tr.timetable")));
  if (h.empty()) into.append(el("small", "ed-muted", t("ed.tr.mapTimes")));
  // --- 2.6 lane n --- (a timetable per day type: every day alike, or Monday to Friday, Saturday, Sundays by themselves)
  busChoices<int>(into, "ed-bus-day", t("ed.n26.bus.days"), {{-1, t("ed.n26.bus.all")}, {0, t("ed.n26.bus.week")}, {1, t("ed.n26.bus.sat")}, {2, t("ed.n26.bus.sun")}}, day, [this](const int& v) {
    day = v;
    again();
  });
  const bool differ = h.size() == 3 && (h[0].every != h[1].every || h[0].from != h[1].from || h[0].to != h[1].to || h[0].every != h[2].every || h[0].from != h[2].from || h[0].to != h[2].to);
  if (day < 0 && differ) into.append(el("small", "ed-muted ed-bus-differ", t("ed.n26.bus.differ")));
  const int shown = day >= 0 && h.size() == 3 ? day : 0;
  headwayRows(into, h.empty() ? every : h[static_cast<size_t>(shown)], [this, line](const patch::Headway& n) {
    BusLineEditor* e = buses();
    message = e && e->setHeadway(line, n, day) ? "" : t("ed.tr.nothing");
    again();
  });
  // --- lane n: end ---
  into.append(iconButton("ed-wide ed-danger ed-bus-delete", "delete", t("ed.tr.deleteLine"), "", [this, line] {
    message.clear();
    if (BusLineEditor* e = buses()) e->deleteLine(line);
    again();
  }));
}

// --- 2.6 lane n ---
std::vector<double> busLineOutline(const World* w, const patch::BusResult& r, int line) {
  std::vector<double> xz;
  if (!w || !r.lines || line < 0 || static_cast<size_t>(line) >= r.lines->lines.size()) return xz;
  const BusLineJson& l = r.lines->lines[static_cast<size_t>(line)];
  // (the route itself: without the way round to where the line back begins)
  const size_t count = l.end && *l.end >= 0 ? std::min(l.w.size(), static_cast<size_t>(*l.end)) : l.w.size();
  int way = 0;
  for (size_t i = 0; i < count; i++) {
    way += l.w[i];
    if (way < 0) continue;
    const int id = way / 2;
    if (static_cast<size_t>(id) >= w->edges.size()) continue;
    const Edge* e = w->edges[id];
    if (!e || e->pl.pts.size() < 6) continue;
    const std::vector<double>& p = e->pl.pts;
    const size_t n = p.size() / 3;
    for (size_t k = 0; k < n; k++) {
      // (way = road × 2 + 1: from its junction b to a)
      const size_t at = (way % 2 == 0 ? k : n - 1 - k) * 3;
      if (xz.size() >= 2 && std::hypot(xz[xz.size() - 2] - p[at], xz.back() - p[at + 2]) < 0.05) continue;
      xz.push_back(p[at]);
      xz.push_back(p[at + 2]);
    }
  }
  return xz;
}
// --- lane n: end ---

std::vector<ShellOutline> BusLinesUi::outlines() const {
  std::vector<ShellOutline> out;
  BusLineEditor* be = buses();
  if (!be) return out;
  // the stops of a new line so far
  if (tool == "busline" && !picked.empty()) {
    ShellOutline o;
    o.closed = false;
    o.active = true;
    o.corners = true;
    for (int p : picked)
      if (const std::optional<patch::LineCall> c = be->callFor(p)) {
        o.xz.push_back(c->x);
        o.xz.push_back(c->z);
      }
    out.push_back(std::move(o));
  }
  // the selected line: its stops in order
  const Editor* ed = host.editor;
  if (ed && ed->selected && ed->selected->kind == "busline") {
    const patch::BusResult& r = be->now();
    const int line = patch::findBusLine(r, ed->selected->ref);
    if (line >= 0) {
      // --- 2.6 lane n --- (the line along the roads it drives – its ways, as the buses take them; its stops marked on
      // it.  Where a road of it is not loaded the drawing jumps to the next that is; a line with no way over the
      // roads – or none of whose roads is loaded – joins its stops, as before)
      const World* w = ed->world().world;
      const std::vector<double> way = busLineOutline(w, r, line);
      if (way.size() >= 4) {
        ShellOutline along;
        along.closed = false;
        along.active = true;
        along.xz = way;
        out.push_back(std::move(along));
        for (const patch::LineCall& c : r.calls[static_cast<size_t>(line)]) {
          ShellOutline stop;
          stop.pin = true;
          stop.active = true;
          stop.closed = false;
          stop.xz = {c.x, c.z};
          out.push_back(std::move(stop));
        }
        return out;
      }
      // --- lane n: end ---
      ShellOutline o;
      o.closed = false;
      o.active = true;
      o.corners = true;
      for (const patch::LineCall& c : r.calls[static_cast<size_t>(line)]) {
        o.xz.push_back(c.x);
        o.xz.push_back(c.z);
      }
      if (o.xz.size() >= 4) out.push_back(std::move(o));
    }
  }
  return out;
}

}  // namespace fs::ed
