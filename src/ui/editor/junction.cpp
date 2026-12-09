// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/junction.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <tuple>

#include "core/geom.h"
#include "core/js.h"
#include "editor/tools/junction.h"
#include "editor/tools/turns.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

std::string metres(double m) { return jsNumberText(std::round(m * 10) / 10) + " m"; }

/** an arrow pointing where an arm lies, seen from the junction with north up */
dom::El armArrow(const Arm& a) {
  const dom::El dir = icon("up");
  const double deg = std::atan2(a.dx, -a.dz) * 180 / PI;
  dir.style("transform", "rotate(" + jsNumberText(std::round(deg)) + "deg)");
  return dir;
}

/** the icon of a kind of thing along a road */
const char* featureIcon(const std::string& kind) {
  if (kind == "zebra") return "zebra";
  if (kind == "crossing" || kind == "signal") return "crossing";
  if (kind == "buildout") return "buildout";
  // (2.4, lane e)
  if (kind == "text") return "roadText";
  if (kind == "zigzag") return "zigzag";
  if (kind == "driveway") return "driveway";
  return "hump";
}

}  // namespace

JunctionUi::JunctionUi(JunctionUiHost host_) : host(std::move(host_)) {}

std::string JunctionUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void JunctionUi::again() {
  if (host.redraw) host.redraw();
}

dom::El JunctionUi::stepper(const std::string& label, const std::string& value, std::function<void()> less, std::function<void()> more, const std::string& cls) {
  const dom::El row = el("div", "ed-row " + cls);
  row.append(el("label", "", label));
  const dom::El ctl = el("div", "ed-ctl");
  ctl.append(iconButton("ed-step ed-less", "", "−", label, std::move(less)), el("output", "", value), iconButton("ed-step ed-more", "", "+", label, std::move(more)));
  row.append(ctl);
  return row;
}

// --- a junction --------------------------------------------------------------------------------------------------

void JunctionUi::inspector(const dom::El& into, const Thing& thing) {
  Editor& ed = *host.editor;
  const World* w = ed.world().world;
  const Node* n = w && thing.ref.n >= 0 ? w->nodes[thing.ref.n] : nullptr;
  if (!n || n->stub) {
    into.append(el("p", "ed-muted", t("ed.notEditable")));
    return;
  }
  // moved with a drag (the ends of its roads go with it)
  const bool moving = host.moving && host.moving();
  const dom::El acts = el("div", "ed-actions ed-jn-actions");
  acts.append(iconButton(std::string("ed-wide ed-jn-move") + (moving ? " on" : ""), "move", t("ed.move"), "", [this, moving] {
    if (host.setMoving) host.setMoving(!moving);
    again();
  }));
  into.append(acts);
  // (2.3, lane A) what rules it: signs, right before left, lights
  control(into, *n);
  // the tabs: one part of the junction at a time
  const dom::El tabs = el("div", "ed-choices ed-jn-tabs");
  for (const char* id : {"roles", "turns", "lanes", "corners", "crossings"}) {
    const std::string k = id;
    tabs.append(iconButton(std::string("ed-choice ed-jn-tab-") + k + (tab == k ? " on" : ""), "", t("ed.jn.tab." + k), "", [this, k] {
      tab = k;
      again();
    }));
  }
  into.append(tabs);
  const dom::El body = el("div", "ed-jn-body");
  if (tab == "turns") turns(body, *n);
  else if (tab == "lanes") lanes(body, *n);
  else if (tab == "corners") corners(body, *n);
  else if (tab == "crossings") crossings(body, *n);
  else roles(body, *n);
  into.append(body);
}

void JunctionUi::roles(const dom::El& into, const Node& n) {
  if (n.ctrl == CTRL_SIGNALS || n.dark || n.ctrl == CTRL_ROUNDABOUT) {
    into.append(el("p", "ed-muted ed-jn-ruled", t(n.ctrl == CTRL_ROUNDABOUT ? "ed.jn.roundabout" : "ed.jn.lights")));
    if (n.ctrl != CTRL_ROUNDABOUT) return;
  }
  into.append(el("small", "ed-muted", t("ed.jn.signs")));
  for (size_t i = 0; i < n.arms.size(); i++) {
    const Arm& a = *n.arms[i];
    const dom::El box = el("div", "ed-jn-arm");
    box.dataset("arm", std::to_string(i));
    const dom::El head = el("div", "ed-jn-name");
    head.append(armArrow(a));
    const std::string name = armName(a);
    head.append(el("strong", "", name.empty() ? t("ed.jn.arm", {{"n", static_cast<double>(i + 1)}}) : name));
    box.append(head);
    if (!a.isApproach) {
      box.append(el("small", "ed-muted", t("ed.jn.leaving")));
      into.append(box);
      continue;
    }
    const dom::El roles = el("div", "ed-choices ed-jn-roles");
    const int arm = static_cast<int>(i);
    for (int r : {static_cast<int>(ROLE_PRIORITY), static_cast<int>(ROLE_YIELD), static_cast<int>(ROLE_STOP), static_cast<int>(ROLE_RBL)}) {
      roles.append(iconButton(std::string("ed-choice ed-jn-role") + std::to_string(r) + (a.role == r ? " on" : ""), "", t("ed.jn.role." + std::to_string(r)), "", [this, arm, r] {
        host.editor->setArmRole(arm, r);
      }));
    }
    box.append(roles);
    // the line where who comes stops or gives way (from the junction's middle)
    const double line = std::max(a.stopS, a.cut);
    box.append(stepper(t("ed.jn.line"), metres(line), [this, arm, line] { host.editor->setStopLine(arm, line - 0.5); }, [this, arm, line] { host.editor->setStopLine(arm, line + 0.5); }, "ed-jn-line"));
    into.append(box);
  }
}

void JunctionUi::turns(const dom::El& into, const Node& n) {
  const World& w = *host.editor->world().world;
  into.append(el("small", "ed-muted", t("ed.jn.turnsHint")));
  for (size_t i = 0; i < n.arms.size(); i++) {
    const Arm& a = *n.arms[i];
    if (!a.isApproach) continue;
    const dom::El box = el("div", "ed-jn-arm");
    box.dataset("arm", std::to_string(i));
    const dom::El head = el("div", "ed-jn-name");
    head.append(armArrow(a));
    const std::string name = armName(a);
    head.append(el("strong", "", t("ed.jn.from", {{"road", name.empty() ? t("ed.jn.arm", {{"n", static_cast<double>(i + 1)}}) : name}})));
    box.append(head);
    const dom::El exits = el("div", "ed-choices ed-jn-exits");
    for (size_t j = 0; j < n.arms.size(); j++) {
      const Arm& b = *n.arms[j];
      if (j == i || !b.isExit) continue;
      const bool banned = turnBanned(w, n, static_cast<int>(i), static_cast<int>(j));
      const std::string to = armName(b).empty() ? t("ed.jn.arm", {{"n", static_cast<double>(j + 1)}}) : armName(b);
      const int from = static_cast<int>(i), into2 = static_cast<int>(j);
      const dom::El btn = iconButton(std::string("ed-choice ed-jn-exit") + (banned ? " ed-off" : " on"), banned ? "tickOff" : "tickOn", to, t(banned ? "ed.jn.banned" : "ed.jn.allowed", {{"road", to}}), [this, from, into2, banned] {
        host.editor->setTurnAllowed(from, into2, banned);
      });
      btn.dataset("to", std::to_string(j));
      btn.prepend(armArrow(b));
      exits.append(btn);
    }
    box.append(exits);
    into.append(box);
  }
}

void JunctionUi::corners(const dom::El& into, const Node& n) {
  if (n.arms.size() < 3) {
    into.append(el("p", "ed-muted", t("ed.jn.noCorners")));
    return;
  }
  into.append(el("small", "ed-muted", t("ed.jn.cornersHint")));
  for (size_t i = 0; i < n.arms.size(); i++) {
    const Arm& a = *n.arms[i];
    const Arm& b = *n.arms[(i + 1) % n.arms.size()];
    const std::string an = armName(a).empty() ? t("ed.jn.arm", {{"n", static_cast<double>(i + 1)}}) : armName(a);
    const std::string bn = armName(b).empty() ? t("ed.jn.arm", {{"n", static_cast<double>((i + 1) % n.arms.size() + 1)}}) : armName(b);
    const double r = i < n.fr.size() ? n.fr[i] : 0;
    const int corner = static_cast<int>(i);
    const dom::El row = stepper(t("ed.jn.corner", {{"a", an}, {"b", bn}}), r > 0 ? metres(r) : t("ed.jn.sharp"), [this, corner, r] { host.editor->setCornerRadius(corner, std::max(0.0, r - 1)); },
                                [this, corner, r] { host.editor->setCornerRadius(corner, r + 1); }, "ed-jn-corner");
    row.dataset("corner", std::to_string(i));
    into.append(row);
  }
  // (2.4, lane e) where each road ends – the cuts as knobs; the corners keep their radii as far as the roads leave room
  into.append(el("small", "ed-muted", t("ed.jn.cutsHint")));
  for (size_t i = 0; i < n.arms.size(); i++) {
    const Arm& a = *n.arms[i];
    const std::string an = armName(a).empty() ? t("ed.jn.arm", {{"n", static_cast<double>(i + 1)}}) : armName(a);
    const double c = a.out ? a.edge->cutA : a.edge->cutB;
    const int arm = static_cast<int>(i);
    const dom::El row = stepper(t("ed.jn.cut", {{"road", an}}), metres(c), [this, arm, c] { host.editor->setArmCut(arm, c - 0.5); }, [this, arm, c] { host.editor->setArmCut(arm, c + 0.5); }, "ed-jn-cut");
    row.dataset("arm", std::to_string(i));
    into.append(row);
  }
}

void JunctionUi::crossings(const dom::El& into, const Node& n) {
  into.append(el("small", "ed-muted", t("ed.jn.crossingsHint")));
  for (size_t i = 0; i < n.arms.size(); i++) {
    const Arm& a = *n.arms[i];
    const dom::El box = el("div", "ed-jn-arm");
    box.dataset("arm", std::to_string(i));
    const dom::El head = el("div", "ed-jn-name");
    head.append(armArrow(a));
    const std::string name = armName(a);
    head.append(el("strong", "", name.empty() ? t("ed.jn.arm", {{"n", static_cast<double>(i + 1)}}) : name));
    box.append(head);
    const int at = armCrossing(a);
    const int now = at < 0 ? -1 : a.edge->xings[static_cast<size_t>(at)].k;
    if (now == XING_SIGNAL) {
      box.append(el("small", "ed-muted", t("ed.along.kind.signal")));
      into.append(box);
      continue;
    }
    const dom::El kinds = el("div", "ed-choices ed-jn-xings");
    const int arm = static_cast<int>(i);
    const std::pair<int, const char*> options[3] = {{-1, "ed.jn.xing.none"}, {static_cast<int>(XING_UNMARKED), "ed.along.kind.crossing"}, {static_cast<int>(XING_ZEBRA), "ed.along.kind.zebra"}};
    for (const auto& [k, key] : options) {
      const int kind = k;
      const dom::El b = iconButton(std::string("ed-choice ed-jn-xing") + std::to_string(k + 1) + (now == k ? " on" : ""), "", t(key), "", [this, arm, kind] { host.editor->setArmCrossing(arm, kind); });
      kinds.append(b);
    }
    box.append(kinds);
    // (2.4, lane e) how wide the crossing is; the road's mouth over a continuous pavement
    if (now >= 0) {
      const double w = a.edge->xings[static_cast<size_t>(at)].w;
      box.append(stepper(t("ed.jn.xingWidth"), metres(w), [this, arm, w] { host.editor->setArmCrossingWidth(arm, w - 0.5); }, [this, arm, w] { host.editor->setArmCrossingWidth(arm, w + 0.5); }, "ed-jn-xingw"));
    }
    const bool mouth = a.edge->mouth != 0;
    const dom::El mk = el("div", "ed-choices ed-jn-mouth");
    mk.append(iconButton(std::string("ed-choice ed-jn-mouth") + (mouth ? " on" : ""), mouth ? "tickOn" : "tickOff", t("ed.jn.mouth"), t("ed.jn.mouthHint"), [this, arm, mouth] { host.editor->setArmMouth(arm, !mouth); }));
    box.append(mk);
    into.append(box);
  }
}

// --- 2.3, lane A: the control, the arrows on the lanes ------------------------------------------------------------

void JunctionUi::control(const dom::El& into, const Node& n) {
  if (n.arms.size() < 3) return;
  const std::string now = controlOf(n);
  const dom::El row = el("div", "ed-row ed-jn-control");
  row.append(el("label", "", t("ed.jn.control")));
  const dom::El set = el("div", "ed-choices");
  const bool fixed = n.ctrl == CTRL_MERGE || n.ctrl == CTRL_ROUNDABOUT || n.ctrl == CTRL_MAP_END;
  for (const std::string& kind : controlKinds()) {
    const char* ic = kind == "signs" ? "priority" : kind == "rbl" ? "rbl" : kind == "lights" ? "signal" : "junction";
    // (a roundabout is made of the junction: a ring of roads of its own – it is not taken away again here, but undone)
    const dom::El b = iconButton(std::string("ed-choice ed-jn-ctl-") + kind + (now == kind ? " on" : ""), ic, t("ed.jn.ctl." + kind), "", [this, kind] {
      roundaboutWhy.clear();
      if (kind == "roundabout") {
        std::string why;
        if (!host.editor->makeRoundabout(ringLanes, ringSplitters, &why)) roundaboutWhy = why;  // (2.6.x roads)
      } else {
        host.editor->setControl(kind);
      }
      again();
    });
    if (fixed && now != kind) b.setAttribute("disabled", "");
    set.append(b);
  }
  row.append(set);
  into.append(row);
  // --- 2.6.x roads --- (how the ring is made, before "Roundabout" is pressed: one or two lanes, splitter islands)
  if (!fixed) {
    const dom::El ring = el("div", "ed-row ed-jn-ring");
    ring.append(el("label", "", t("ed.roads.rb.ring")));
    const dom::El ch = el("div", "ed-choices");
    for (int k : {1, 2})
      ch.append(iconButton(std::string("ed-choice ed-jn-ring") + std::to_string(k) + (ringLanes == k ? " on" : ""), "road", t(k == 1 ? "ed.roads.rb.oneLane" : "ed.roads.rb.twoLanes"), "", [this, k] {
        ringLanes = k;
        again();
      }));
    ch.append(iconButton(std::string("ed-choice ed-jn-splitters") + (ringSplitters ? " on" : ""), ringSplitters ? "tickOn" : "tickOff", t("ed.roads.rb.splitters"), t("ed.roads.rb.splittersHint"), [this] {
      ringSplitters = !ringSplitters;
      again();
    }));
    ring.append(ch);
    into.append(ring);
  }
  // --- roads: end ---
  if (!roundaboutWhy.empty()) into.append(el("p", "ed-muted ed-jn-rbwhy", t(roundaboutWhy.rfind("n26:", 0) == 0 ? "ed.n26.rb.no." + roundaboutWhy.substr(4) : "ed.jn.rbNo." + roundaboutWhy)));  // (2.6 lane n: its own reasons)
  if (fixed) into.append(el("small", "ed-muted ed-jn-fixed", t(n.ctrl == CTRL_ROUNDABOUT ? "ed.jn.roundaboutFixed" : "ed.jn.ctlFixed")));
  // --- 2.6 lane n --- (a roundabout taken away again: back to one junction in the ring's middle)
  if (n.ctrl == CTRL_ROUNDABOUT) {
    const dom::El acts = el("div", "ed-actions ed-jn-unround");
    acts.append(iconButton("ed-wide ed-jn-unroundabout", "junction", t("ed.n26.rb.remove"), t("ed.n26.rb.removeHint"), [this] {
      std::string why;
      roundaboutWhy.clear();
      if (!host.editor->removeRoundabout(&why) && !why.empty()) roundaboutWhy = "n26:" + why;
      again();
    }));
    into.append(acts);
  }
  // --- lane n: end ---
  // lights: their programme is changed in their own sheet
  if (now == "lights" && n.sc >= 0) {
    const int sc = n.sc;
    const dom::El acts = el("div", "ed-actions ed-jn-lights");
    acts.append(iconButton("ed-wide ed-jn-programme", "signal", t("ed.jn.programme"), "", [this, sc] { host.editor->selectSignal(sc); }));
    into.append(acts);
  }
}

void JunctionUi::lanes(const dom::El& into, const Node& n) {
  const World& w = *host.editor->world().world;
  into.append(el("small", "ed-muted", t("ed.lanes.hint")));
  const dom::El acts = el("div", "ed-actions ed-jn-usual");
  acts.append(iconButton("ed-wide ed-jn-usualOn", "turnStraight", t("ed.lanes.usual"), "", [this] { host.editor->setUsualArrows(true); }),
              iconButton("ed-wide ed-jn-usualOff", "delete", t("ed.lanes.noArrows"), "", [this] { host.editor->setUsualArrows(false); }));
  into.append(acts);
  for (size_t i = 0; i < n.arms.size(); i++) {
    const Arm& a = *n.arms[i];
    if (!a.isApproach) continue;
    const ArmLanes l = armLanes(a);
    if (l.lanes <= 0) continue;
    const dom::El box = el("div", "ed-jn-arm");
    box.dataset("arm", std::to_string(i));
    const dom::El head = el("div", "ed-jn-name");
    head.append(armArrow(a));
    const std::string name = armName(a);
    head.append(el("strong", "", t("ed.jn.from", {{"road", name.empty() ? t("ed.jn.arm", {{"n", static_cast<double>(i + 1)}}) : name}})));
    box.append(head);
    const int ways = armWays(w, n, a);
    const std::vector<int> bits = laneTurns(l.spec, l.lanes);
    for (int k = 0; k < l.lanes; k++) {
      const dom::El row = el("div", "ed-row ed-jn-lane");
      row.dataset("lane", std::to_string(k));
      row.append(el("label", "", t("ed.lanes.lane", {{"n", static_cast<double>(k + 1)}, {"of", static_cast<double>(l.lanes)}})));
      const dom::El set = el("div", "ed-choices");
      const int now = bits[static_cast<size_t>(k)];
      const int arm = static_cast<int>(i);
      for (const auto& [bit, ic, key] : {std::tuple<int, const char*, const char*>{TURN_BIT_LEFT, "turnLeft", "ed.lanes.left"}, {TURN_BIT_STRAIGHT, "turnStraight", "ed.lanes.straight"}, {TURN_BIT_RIGHT, "turnRight", "ed.lanes.right"}}) {
        // (a way the junction does not have from here is not offered – unless the lane says it)
        if (!(ways & bit) && !(now & bit)) continue;
        const bool on = (now & bit) != 0;
        const int to = now ^ bit;
        const int lane = k;
        const dom::El b = iconButton(std::string("ed-choice ed-jn-turn") + std::to_string(bit) + (on ? " on" : ""), ic, t(key), "", [this, arm, lane, to] { host.editor->setArmLaneTurns(arm, lane, to); });
        set.append(b);
      }
      row.append(set);
      box.append(row);
    }
    into.append(box);
  }
}

// --- a road -----------------------------------------------------------------------------------------------------

void JunctionUi::roadExtra(const dom::El& into, const Thing& thing) {
  Editor& ed = *host.editor;
  if (thing.kind != "edge" || !thing.editable() || !ed.others.empty() || !ed.host().map || !ed.host().map->pieces) return;
  const World* w = ed.world().world;
  const Edge* e = w && thing.ref.n >= 0 ? w->edges[thing.ref.n] : nullptr;
  if (!e) return;
  // its junctions
  const dom::El acts = el("div", "ed-actions ed-road-junctions");
  for (int end = 0; end < 2; end++) {
    const Node* n = end == 0 ? e->a : e->b;
    if (!n || n->stub || n->arms.size() < 3) continue;
    const int id = n->id;
    acts.append(iconButton(std::string("ed-wide ed-road-junction") + (end ? "B" : "A"), "junction", t(end ? "ed.road.junctionB" : "ed.road.junctionA"), "", [this, id] { host.editor->selectJunction(id); }));
  }
  into.append(acts);
  along(into, thing, *e);
}

void JunctionUi::along(const dom::El& into, const Thing& thing, const Edge& e) {
  const dom::El box = el("div", "ed-along");
  box.append(el("h4", "", t("ed.along.title")));
  const std::vector<RoadFeature> feats = roadFeatures(e);
  // the road from its start to its end, with a mark for each thing on it
  const dom::El bar = el("div", "ed-along-bar");
  bar.append(el("span", "ed-along-end", "a"));
  const dom::El line = el("div", "ed-along-line");
  for (const RoadFeature& f : feats) {
    const dom::El mark = el("span", "ed-along-mark ed-along-" + f.kind);
    mark.style("left", jsNumberText(std::round(std::max(0.0, std::min(1.0, f.s / std::max(1.0, e.len))) * 1000) / 10) + "%");
    mark.title(t("ed.along.kind." + f.kind) + " · " + metres(f.s));
    // (2.4, lane e: a mark dragged along the bar moves its thing there – one step when it is let go)
    if (f.kind != "signal") dragMark(mark, line, f, e.len);
    line.append(mark);
  }
  bar.append(line);
  bar.append(el("span", "ed-along-end", "b"));
  box.append(bar);
  if (feats.empty()) box.append(el("small", "ed-muted", t("ed.along.none")));
  for (const RoadFeature& f : feats) {
    const std::string kind = f.kind;
    const int index = f.index;
    const double s = f.s;
    std::string label = t("ed.along.kind." + kind);
    if (kind == "buildout" || kind == "driveway" || (kind == "zigzag" && f.side != 0)) label += " · " + t(f.side > 0 ? "ed.along.left" : "ed.along.right");
    const dom::El row = el("div", "ed-row ed-along-row");
    row.dataset("kind", kind);
    row.dataset("index", std::to_string(index));
    const dom::El name = el("label", "");
    name.append(icon(featureIcon(kind)));
    name.append(el("span", "", label));
    row.append(name);
    if (kind == "signal") {
      row.append(el("output", "", metres(s)));
      box.append(row);
      continue;
    }
    const dom::El ctl = el("div", "ed-ctl");
    ctl.append(iconButton("ed-step ed-less", "left", "", t("ed.along.back"), [this, kind, index, s] { host.editor->moveRoadFeature(kind, index, s - 2); }), el("output", "", metres(s)),
               iconButton("ed-step ed-more", "right", "", t("ed.along.on"), [this, kind, index, s] { host.editor->moveRoadFeature(kind, index, s + 2); }),
               iconButton("ed-step ed-danger ed-along-remove", "delete", "", t("ed.delete"), [this, kind, index] { host.editor->removeRoadFeature(kind, index); }));
    row.append(ctl);
    box.append(row);
    // (2.4, lane e) a stretch's length; a road text's words and the way it is read
    if (kind == "zigzag" || kind == "driveway") {
      const double len = f.len, step = kind == "zigzag" ? 5 : 1;
      box.append(stepper(t("ed.along.length"), metres(len), [this, kind, index, len, step] { host.editor->resizeRoadFeature(kind, index, len - step); },
                         [this, kind, index, len, step] { host.editor->resizeRoadFeature(kind, index, len + step); }, "ed-along-len"));
    }
    if (kind == "text") roadText(box, f);
  }
  // new ones: where the road was tapped
  PolyProjection at;
  projectOnPolyline(e.pl, thing.x, thing.z, at);
  const double s = at.s;
  const int side = at.off >= 0 ? 1 : -1;
  box.append(el("small", "ed-muted", t("ed.along.hint")));
  const dom::El adds = el("div", "ed-choices ed-along-add");
  for (const char* k : {"zebra", "crossing", "hump", "table", "cushion", "buildout", "text", "zigzag", "driveway"}) {
    const std::string kind = k;
    const dom::El b = iconButton("ed-choice ed-along-add-" + kind, featureIcon(kind), t("ed.along.kind." + kind), t("ed.along.addHere"), [this, kind, s, side] { host.editor->addRoadFeature(kind, s, side); });
    adds.append(b);
  }
  box.append(adds);
  into.append(box);
}

// --- 2.4, lane e: a road text's words, a mark dragged ------------------------------------------------------------------

void JunctionUi::roadText(const dom::El& into, const RoadFeature& f) {
  const int index = f.index, dir = f.side;
  const dom::El row = el("div", "ed-row ed-along-text");
  row.append(el("label", "", t("ed.along.words")));
  const dom::El input = el("input", "ed-text ed-along-words");
  input.type("text");
  input.value(f.text);
  input.setAttribute("maxlength", "12");
  input.setAttribute("autocapitalize", "characters");
  input.title(t("ed.along.wordsHint"));
  input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  input.onchange([this, input, index, dir] {
    host.editor->setRoadText(index, input.value(), dir);
    again();
  });
  row.append(input);
  into.append(row);
  // the usual ones a tap away; the way it is read
  const dom::El set = el("div", "ed-choices ed-along-texts");
  for (const std::string& w : roadTextChoices()) {
    const std::string words = w;
    set.append(iconButton(std::string("ed-choice") + (w == f.text ? " on" : ""), "", w, "", [this, index, words, dir] { host.editor->setRoadText(index, words, dir); }));
  }
  const std::string text = f.text;
  set.append(iconButton("ed-choice ed-along-turn", dir > 0 ? "up" : "down", t(dir > 0 ? "ed.along.readAB" : "ed.along.readBA"), t("ed.along.turnText"),
                        [this, index, text, dir] { host.editor->setRoadText(index, text, -dir); }));
  into.append(set);
}

void JunctionUi::dragMark(const dom::El& mark, const dom::El& line, const RoadFeature& f, double len) {
  struct Drag {
    bool on = false;
    double x0 = 0, s = 0;
  };
  const auto d = std::make_shared<Drag>();
  const std::string kind = f.kind;
  const int index = f.index;
  const double s0 = f.s;
  mark.setAttribute("role", "slider");
  mark.setAttribute("aria-label", t("ed.along.drag"));
  mark.onpointerdown([d, mark, s0](dom::Event& e) {
    e.stopPropagation();
    e.preventDefault();
    d->on = true;
    d->x0 = e.clientX;
    d->s = s0;
    mark.setPointerCapture(e.pointerId);
  });
  mark.onpointermove([d, mark, line, s0, len](dom::Event& e) {
    if (!d->on) return;
    e.stopPropagation();
    const dom::Rect r = line.getBoundingClientRect();
    // (the bar is the road: its width is the road's length)
    const double perPx = r.width > 1 ? len / r.width : 0;
    d->s = std::round(std::max(0.0, std::min(len, s0 + (e.clientX - d->x0) * perPx)) * 2) / 2;
    mark.style("left", jsNumberText(std::round(d->s / std::max(1.0, len) * 1000) / 10) + "%");
  });
  mark.onpointerup([this, d, kind, index, s0](dom::Event& e) {
    if (!d->on) return;
    d->on = false;
    e.stopPropagation();
    if (std::abs(d->s - s0) >= 0.5) host.editor->moveRoadFeature(kind, index, d->s);
    again();
  });
  mark.onpointercancel([this, d](dom::Event&) {
    if (!d->on) return;
    d->on = false;
    again();
  });
}

std::vector<ShellOutline> JunctionUi::outlines() const {
  std::vector<ShellOutline> out;
  const Editor& ed = *host.editor;
  if (!ed.selected || ed.selected->kind != "edge" || !ed.others.empty()) return out;
  const World* w = ed.world().world;
  const Edge* e = w && ed.selected->ref.n >= 0 ? w->edges[ed.selected->ref.n] : nullptr;
  if (!e) return out;
  for (const RoadFeature& f : roadFeatures(*e)) {
    PolySample p;
    samplePolyline(e->pl, f.s, p);
    ShellOutline o;
    o.xz = {p.x, p.z};
    o.pin = true;
    o.active = true;
    out.push_back(std::move(o));
  }
  return out;
}

}  // namespace fs::ed
