// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/programme.h"

#include <cmath>

#include "core/js.h"
#include "ui/editor/icons.h"
#include "world/lanes.h"

namespace fs::ed {

namespace {

using dom::el;

std::string seconds(double s) { return jsNumberText(std::round(s * 10) / 10) + " s"; }

std::string hourText(double h) {
  const int whole = (static_cast<int>(std::round(h)) % 24 + 24) % 24;
  return (whole < 10 ? "0" : "") + std::to_string(whole) + ":00";
}

}  // namespace

ProgrammePanel::ProgrammePanel(ProgrammeHost host_) : host(std::move(host_)) {}

std::string ProgrammePanel::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void ProgrammePanel::edit(const Thing& signal, const std::function<bool(std::vector<Phase>&)>& change) {
  std::vector<Phase> phases = phasesOf(signal.record);
  if (!change(phases)) return;
  host.editor->set("phases", phasesJson(phases));
}

dom::El ProgrammePanel::stepper(const std::string& label, const std::string& value, std::function<void()> less, std::function<void()> more, const std::string& cls) {
  const dom::El row = el("div", "ed-row " + cls);
  row.append(el("label", "", label));
  const dom::El ctl = el("div", "ed-ctl");
  ctl.append(iconButton("ed-step ed-less", "", "−", label, std::move(less)), el("output", "", value), iconButton("ed-step ed-more", "", "+", label, std::move(more)));
  row.append(ctl);
  return row;
}

dom::El ProgrammePanel::strip(const ProgrammeView& v, const Thing& signal) {
  const dom::El out = el("div", "ed-sig-strip");
  const World* world = host.editor->world().world;
  const std::vector<SignalArm> arms = world ? signalArms(*world, signal.ref.n) : std::vector<SignalArm>();
  // the scale: a box every ten seconds, as wide as they are
  const dom::El scale = el("div", "ed-sig-row ed-sig-scale");
  scale.append(el("span", "ed-sig-name"));
  const dom::El marks = el("div", "ed-sig-bar");
  for (double at = 0; at < v.cycle; at += 10) {
    const dom::El m = el("span", "ed-sig-tick", jsNumberText(at));
    m.style("flex", jsNumberText(std::min(10.0, v.cycle - at)) + " 0 0");
    marks.append(m);
  }
  scale.append(marks);
  out.append(scale);
  const dom::El rows = el("div", "ed-sig-rows");
  for (int g = 0; g < v.groups; g++) {
    const dom::El row = el("div", "ed-sig-row");
    row.dataset("group", std::to_string(g));
    // which approaches the group is: an arrow pointing the way their vehicles come from, and the road
    const dom::El name = el("span", "ed-sig-name");
    name.append(el("strong", "", std::to_string(g + 1)));
    std::string roads;
    for (const SignalArm& a : arms) {
      if (a.group != g) continue;
      const dom::El dir = icon("up");
      // (the icon points up: turned to where the approach lies, seen from the junction with north up)
      dir.style("transform", "rotate(" + jsNumberText(std::round(a.bearing)) + "deg)");
      name.append(dir);
      // (2.4, N5: an arrow signal of its own – the turn it is for)
      if (a.turn >= 0) {
        const dom::El way = icon(a.turn == TURN_LEFT ? "turnLeft" : a.turn == TURN_RIGHT ? "turnRight" : "turnStraight");
        way.addClass("ed-sig-turn");
        name.append(way);
      }
      if (!a.road.empty() && roads.find(a.road) == std::string::npos) roads += (roads.empty() ? "" : ", ") + a.road;
    }
    if (!roads.empty()) name.title(roads);
    row.append(name);
    const dom::El bar = el("div", "ed-sig-bar");
    for (const Run& r : v.rows[static_cast<size_t>(g)]) {
      const dom::El run = el("span", std::string("ed-sig-run ed-sig-") + r.state);
      run.style("flex", jsNumberText(r.len) + " 0 0");
      run.title(t(std::string("ed.sig.state.") + r.state) + " · " + seconds(r.len));
      run.dataset("state", std::string(1, r.state));
      run.dataset("len", jsNumberText(r.len));
      bar.append(run);
    }
    row.append(bar);
    rows.append(row);
  }
  cursor = el("div", "ed-sig-cursor");
  cursor.hidden(true);
  rows.append(cursor);
  out.append(rows);
  return out;
}

void ProgrammePanel::draw(const dom::El& into, const Thing& signal) {
  Editor& ed = *host.editor;
  const ProgrammeView v = viewProgramme(signal.record);
  controller = signal.ref.n;
  cycle = v.cycle;
  into.append(strip(v, signal));
  tick();
  // --- 2.3, lane A: the junction these lights rule – its control (signs, right before left, lights), its lanes ---
  if (const World* w = ed.world().world) {
    for (const Node* n : w->nodes) {
      if (!n || n->stub || n->sc != signal.ref.n || n->arms.size() < 3) continue;
      const int id = n->id;
      const dom::El acts = el("div", "ed-actions ed-sig-junction");
      acts.append(iconButton("ed-wide ed-sig-tojunction", "junction", t("ed.sig.junction"), "", [this, id] { host.editor->selectJunction(id); }));
      into.append(acts);
      break;
    }
  }
  // --- 2.3, lane A: end ---

  // --- the cycle, the offset, the lights running ---
  const dom::El facts = el("div", "ed-row ed-sig-facts");
  facts.append(el("strong", "ed-sig-cycle", t("ed.sig.cycle", {{"n", std::round(v.cycle * 10) / 10}})));
  if (host.running && host.setRunning) {
    const bool on = host.running();
    const dom::El run = iconButton(std::string("ed-choice ed-sig-run-btn") + (on ? " on" : ""), on ? "pause" : "play", t("ed.sig.run"), "", [this, on] {
      host.setRunning(!on);
      host.editor->select(host.editor->selected);
    });
    run.setAttribute("aria-pressed", on ? "true" : "false");
    facts.append(run);
  }
  into.append(facts);
  const double off = v.offset;
  const auto setOff = [this, cyc = v.cycle](double to) {
    // (an offset is a place in the cycle)
    double o = cyc > 0 ? std::fmod(to, cyc) : 0;
    if (o < 0) o += cyc;
    host.editor->set("off", Json(std::round(o * 10) / 10));
  };
  into.append(stepper(t("ed.sig.offset"), seconds(off), [setOff, off] { setOff(off - 1); }, [setOff, off] { setOff(off + 1); }, "ed-sig-offset"));

  // --- the times between the main phases ---
  into.append(el("h4", "", t("ed.sig.between")));
  for (const PhaseKind kind : {PhaseKind::Amber, PhaseKind::RedAmber, PhaseKind::AllRed}) {
    const std::optional<double> d = kindDuration(v.phases, kind);
    if (!d) continue;
    const bool mixed = !(*d == *d);
    double from = 0;
    for (size_t k = 0; k < v.phases.size(); k++)
      if (v.kinds[k] == kind) {
        from = v.phases[k].d;
        break;
      }
    const Thing thing = signal;
    const auto put = [this, thing, kind](double to) {
      edit(thing, [kind, to](std::vector<Phase>& phases) { return setKindDuration(phases, kind, to); });
    };
    const dom::El row = stepper(t(std::string("ed.sig.kind.") + phaseKindName(kind)), mixed ? "…" : seconds(*d), [put, from] { put(from - 1); }, [put, from] { put(from + 1); }, "ed-sig-kind");
    row.dataset("kind", phaseKindName(kind));
    into.append(row);
  }

  // --- the phases, in their order ---
  into.append(el("h4", "", t("ed.sig.phases")));
  const dom::El list = el("div", "ed-sig-phases");
  for (size_t k = 0; k < v.phases.size(); k++) {
    const Phase& p = v.phases[k];
    const Thing thing = signal;
    const int groups = v.groups;
    const dom::El row = el("div", std::string("ed-sig-phase ed-sig-is-") + phaseKindName(v.kinds[k]));
    row.dataset("phase", std::to_string(k));
    const dom::El head = el("div", "ed-row");
    head.append(el("label", "", std::to_string(k + 1) + " · " + t(std::string("ed.sig.kind.") + phaseKindName(v.kinds[k]))));
    const dom::El ctl = el("div", "ed-ctl");
    const double d = p.d;
    ctl.append(iconButton("ed-step ed-less", "", "−", "", [this, thing, k, d] { edit(thing, [k, d](std::vector<Phase>& ph) { return setPhaseDuration(ph, k, d - 1); }); }),
               el("output", "", seconds(d)),
               iconButton("ed-step ed-more", "", "+", "", [this, thing, k, d] { edit(thing, [k, d](std::vector<Phase>& ph) { return setPhaseDuration(ph, k, d + 1); }); }));
    head.append(ctl);
    row.append(head);
    // what each group shows: a tap goes on to the next colour
    const dom::El cells = el("div", "ed-sig-cells");
    for (int g = 0; g < groups; g++) {
      const char c = letterAt(p, g);
      const dom::El cell = iconButton(std::string("ed-sig-cell ed-sig-") + c, "", std::to_string(g + 1), t(std::string("ed.sig.state.") + c),
                                      [this, thing, k, g, groups] { edit(thing, [k, g, groups](std::vector<Phase>& ph) { return cyclePhaseLetter(ph, k, g, groups); }); });
      cell.dataset("state", std::string(1, c));
      cells.append(cell);
    }
    const dom::El order = el("div", "ed-sig-order");
    const dom::El up = iconButton("ed-up", "up", "", t("ed.sig.earlier"), [this, thing, k] { edit(thing, [k](std::vector<Phase>& ph) { return movePhase(ph, k, -1); }); });
    up.disabled(k == 0);
    const dom::El down = iconButton("ed-down", "down", "", t("ed.sig.later"), [this, thing, k] { edit(thing, [k](std::vector<Phase>& ph) { return movePhase(ph, k, 1); }); });
    down.disabled(k + 1 >= v.phases.size());
    const dom::El copy = iconButton("ed-copy", "duplicate", "", t("ed.duplicate"), [this, thing, k] { edit(thing, [k](std::vector<Phase>& ph) { return addPhase(ph, k); }); });
    const dom::El gone = iconButton("ed-danger ed-gone", "delete", "", t("ed.delete"), [this, thing, k] { edit(thing, [k](std::vector<Phase>& ph) { return removePhase(ph, k); }); });
    gone.disabled(v.phases.size() <= 1);
    order.append(up, down, copy, gone);
    const dom::El under = el("div", "ed-sig-under");
    under.append(cells, order);
    row.append(under);
    list.append(row);
  }
  into.append(list);

  // --- what is wrong with it ---
  for (const ProgrammeFinding& f : checkProgramme(v)) {
    const dom::El p = el("p", "ed-finding", t("ed.sig.find." + f.what, {{"g", static_cast<double>(f.group + 1)}, {"phase", static_cast<double>(f.phase + 1)}}));
    p.dataset("finding", f.what);
    into.append(p);
  }

  // --- per group: its green, the people's time, the green-arrow plate ---
  into.append(el("h4", "", t("ed.sig.groups")));
  std::vector<int> plates;
  if (signal.record.at("ga").isArray())
    for (const Json& e : signal.record.at("ga").array) plates.push_back(static_cast<int>(e.asNum()));
  plates.resize(static_cast<size_t>(v.groups), 0);
  for (int g = 0; g < v.groups; g++) {
    const dom::El row = el("div", "ed-row ed-sig-group");
    row.dataset("group", std::to_string(g));
    row.append(el("label", "", t("ed.sig.groupFacts", {{"g", static_cast<double>(g + 1)},
                                                       {"green", std::round(v.green[static_cast<size_t>(g)] * 10) / 10},
                                                       {"walk", std::round(v.walk[static_cast<size_t>(g)] * 10) / 10}})));
    const dom::El set = el("div", "ed-choices");
    set.append(el("span", "ed-muted", t("ed.sig.arrow")));
    const std::pair<int, const char*> WAYS[] = {{0, "ed.sig.arrow.auto"}, {1, "ed.sig.arrow.none"}, {2, "ed.sig.arrow.all"}};
    for (const auto& [mode, key] : WAYS) {
      const bool is = plates[static_cast<size_t>(g)] == mode;
      const int m = mode;
      const dom::El b = iconButton(std::string("ed-choice ed-sig-arrow") + (is ? " on" : ""), "", t(key), "", [this, plates, g, m] {
        std::vector<int> now = plates;
        now[static_cast<size_t>(g)] = m;
        // (all as worked out: the record says nothing)
        bool any = false;
        Json list = Json::makeArray();
        for (int v2 : now) {
          any = any || v2 != 0;
          list.push(Json(v2));
        }
        host.editor->set("ga", any ? list : Json());
      });
      b.dataset("mode", std::to_string(mode));
      b.setAttribute("aria-pressed", is ? "true" : "false");
      set.append(b);
    }
    row.append(set);
    into.append(row);
  }

  // --- 2.4 (N5): arrow signals per turn – for each approach, the turns it can have a light of its own for ---
  if (const World* w = ed.world().world) {
    bool head = false;
    for (const SignalArm& a : signalArms(*w, signal.ref.n)) {
      if (a.turn >= 0 || a.node < 0 || a.arm < 0) continue;
      const Node* n = w->nodes[a.node];
      if (!n || static_cast<size_t>(a.arm) >= n->arms.size()) continue;
      const Arm& arm = *n->arms[static_cast<size_t>(a.arm)];
      const int ways = turnsWithSignal(*w, arm);
      if (!ways) continue;
      if (!head) {
        into.append(el("h4", "", t("ed.sig.turns")));
        into.append(el("p", "ed-muted ed-sig-turns-hint", t("ed.sig.turnsHint")));
        head = true;
      }
      const dom::El row = el("div", "ed-row ed-sig-turns");
      row.dataset("node", std::to_string(a.node));
      row.dataset("arm", std::to_string(a.arm));
      const dom::El name = el("label", "ed-sig-name");
      const dom::El dir = icon("up");
      dir.style("transform", "rotate(" + jsNumberText(std::round(a.bearing)) + "deg)");
      // (v24-fix3: a road without a name is said by where it comes from – its group's number said nothing)
      static const char* const FROM[] = {"n", "ne", "e", "se", "s", "sw", "w", "nw"};
      const int octant = static_cast<int>(std::floor(std::fmod(a.bearing + 22.5, 360.0) / 45)) & 7;
      name.append(dir, el("span", "", a.road.empty() ? t(std::string("ed.sig.from.") + FROM[octant]) : a.road));
      row.append(name);
      const dom::El set = el("div", "ed-choices");
      for (const int turn : {static_cast<int>(TURN_LEFT), static_cast<int>(TURN_STRAIGHT), static_cast<int>(TURN_RIGHT)}) {
        if (!(ways & (1 << turn))) continue;
        const bool is = arm.turnLamp[turn] >= 0;
        const int node = a.node, which = a.arm;
        const dom::El b = iconButton(std::string("ed-choice ed-sig-turn-btn") + (is ? " on" : ""), turn == TURN_LEFT ? "turnLeft" : turn == TURN_RIGHT ? "turnRight" : "turnStraight",
                                     t("ed.sig.turn." + std::to_string(turn)), "", [this, node, which, turn, is] { host.editor->setTurnSignal(node, which, turn, !is); });
        b.dataset("turn", std::to_string(turn));
        b.setAttribute("aria-pressed", is ? "true" : "false");
        set.append(b);
      }
      row.append(set);
      into.append(row);
    }
  }

  // --- the pedestrians' button ---
  {
    const bool is = v.ped;
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-sig-ped") + (is ? " on" : ""), is ? "check" : "", t("ed.sig.ped"), "", [this, is] { host.editor->set("ped", Json(!is)); });
    b.setAttribute("role", "switch");
    b.setAttribute("aria-checked", is ? "true" : "false");
    into.append(b);
  }

  // --- out of order; switched off by the hour ---
  {
    const dom::El row = el("div", "ed-row ed-sig-out");
    row.append(el("label", "", t("ed.sig.out")));
    const double now = signal.record.at("out").isNumber() ? signal.record.at("out").number : 1;
    const dom::El set = el("div", "ed-choices");
    const std::pair<double, const char*> RATES[] = {{0, "ed.sig.out.never"}, {1, "ed.sig.out.usual"}, {4, "ed.sig.out.more"}, {20, "ed.sig.out.often"}};
    for (const auto& [rate, key] : RATES) {
      const bool is = now == rate;
      const double r = rate;
      const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), "", t(key), "", [this, r] { host.editor->set("out", r == 1 ? Json() : Json(r)); });
      b.dataset("rate", jsNumberText(rate));
      b.setAttribute("aria-pressed", is ? "true" : "false");
      set.append(b);
    }
    row.append(set);
    into.append(row);
  }
  {
    const bool is = signal.record.at("nf").isNumber() && signal.record.at("nt").isNumber();
    const double from = is ? signal.record.at("nf").number : 23, to = is ? signal.record.at("nt").number : 5;
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-sig-night") + (is ? " on" : ""), is ? "check" : "", t("ed.sig.night"), "", [this, is] {
      // (one step: both hours, or none)
      Json hours = Json::makeObject();
      hours.set("nf", is ? Json() : Json(23));
      hours.set("nt", is ? Json() : Json(5));
      host.editor->setMembers(hours);
    });
    b.setAttribute("role", "switch");
    b.setAttribute("aria-checked", is ? "true" : "false");
    into.append(b);
    if (is) {
      const auto wrap = [](double h) { return std::fmod(std::fmod(h, 24) + 24, 24); };
      into.append(stepper(t("ed.sig.nightFrom"), hourText(from), [this, from, wrap] { host.editor->set("nf", Json(wrap(from - 1))); }, [this, from, wrap] { host.editor->set("nf", Json(wrap(from + 1))); }, "ed-sig-from"));
      into.append(stepper(t("ed.sig.nightTo"), hourText(to), [this, to, wrap] { host.editor->set("nt", Json(wrap(to - 1))); }, [this, to, wrap] { host.editor->set("nt", Json(wrap(to + 1))); }, "ed-sig-to"));
    }
  }

  into.append(iconButton("ed-wide ed-sig-restore", "undo", t("ed.sig.restore"), "", [this] { host.editor->restoreSignal().detach(); }));
}

void ProgrammePanel::tick() {
  if (!cursor) return;
  const double at = host.cycleTime && controller >= 0 ? host.cycleTime(controller) : JS_NAN;
  if (!(at == at) || cycle <= 0) {
    cursor.hidden(true);
    return;
  }
  cursor.hidden(false);
  // (the rows' names take the first part of the row: the bar begins behind them – editor.css keeps the two in step)
  cursor.style("left", "calc(var(--ed-sig-name) + (100% - var(--ed-sig-name)) * " + jsNumberText(std::round(at / cycle * 10000) / 10000) + ")");
}

}  // namespace fs::ed
