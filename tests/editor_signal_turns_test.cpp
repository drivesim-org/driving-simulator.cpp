// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Separate arrow signals per turn (2.4, N5 – src/editor/tools/signal*, src/ui/editor/programme*, world/lanes.cpp
 * `yields`, the traffic; docs/EDITOR.md 5.6 "as built (2.4.0)"), on the test town with lights at its middle junction –
 * a T: the main road west–east (group 1), the side road from the south (group 2):
 *
 *  - the model: a programme with an arrow group put in before the approach's green, and taken out again (the
 *    programme as it was); the group an arrow takes; the turns an approach can have one for;
 *  - the editor: the approach from the east gets a left arrow – one step of two operations (the controller's phases
 *    and groups, the junction's arms) –, the world's junction and the running lights have it, the lane graph lets
 *    the protected left turn go without giving way; undo, redo, "restore the map's programme", Done and the map
 *    loaded again with the patch;
 *  - the traffic: a car turning left from the east waits at its line for its arrow while a car from the west goes
 *    straight through on the main green, and turns once the arrow is green – while the main road has red;
 *  - the heads: an arrow head of three lamps beside each main head of the approach, lit as its group;
 *  - the screen: the approaches with their turns as buttons, pressed through the in-memory page;
 *  - the rule monitor: who turns left from that approach on the main green (the arrow red) drives through a red
 *    light, who goes straight on does not;
 *  - solid lines between the lanes of one direction (EF_SOLID_LANES): set in the road's inspector, the world's road
 *    has them, and the rule monitor reports a change of lanes over them (not over a broken line).
 */
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/signal.h"
#include "editor_place.h"
#include "editor_townmap.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "render/actors.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "town.h"
#include "ui/editor/programme.h"
#include "ui/editor/texts.h"
#include "world/lanes.h"

using namespace fs;
using namespace fs::ed;
using dom::El;
using edtest::TownMap;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

const std::vector<ed::Phase> USUAL = {{28, "GR"}, {3, "AR"}, {1, "RR"}, {1, "RY"}, {18, "RG"}, {3, "RA"}, {1, "RR"}, {1, "YR"}};

std::string spelled(const std::vector<ed::Phase>& p) {
  std::string out;
  for (const ed::Phase& x : p) out += x.s + "/";
  return out;
}

/** the lane of the street from grid point (i0, j0) that arrives at the junction (i, j) */
Lane* laneTo(TownMap& m, int i0, int j0, int i, int j) {
  const LaneGraph::EdgeLanes* el = m.lanes->edgeLanes[m.town.street(i0, j0, i, j)];
  const Node* node = m.map->world.nodes[m.town.node(i, j)];
  if (!el) return nullptr;
  for (Lane* l : el->fwd)
    if (l->to == node) return l;
  for (Lane* l : el->back)
    if (l->to == node) return l;
  return nullptr;
}

Connector* outOf(Lane* lane, int turn) {
  if (!lane) return nullptr;
  for (Connector* c : lane->out)
    if (c->turn == turn) return c;
  return nullptr;
}

/** does `c` give way to the path `other` (−1: they do not meet) */
int yieldsTo(const Connector* c, const Connector* other) {
  if (!c || !other) return -1;
  for (const Conflict& k : c->conflicts)
    if (k.other == other) return k.yield ? 1 : 0;
  return -1;
}

std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

void model() {
  // the left arrow of the main road (group 0) as group 2: before the main road's red and amber
  const std::vector<ed::Phase> with = withTurnGroup(USUAL, 2, 0, 2, 8);
  CHECK(with.size() == 12, "four phases more: %zu", with.size());
  CHECK(spelled(with) == "GRR/ARR/RRR/RYR/RGR/RAR/RRR/RRY/RRG/RRA/RRR/YRR/", "the arrow's phases before the main road's green: %s", spelled(with).c_str());
  double cycle = 0;
  for (const ed::Phase& p : with) cycle += p.d;
  CHECK(cycle == 56 + 1 + 8 + 3 + 2 && with[8].d == 8, "the cycle %.0f s", cycle);
  Json record = Json::makeObject();
  record.set("groups", Json(3));
  record.set("phases", phasesJson(with));
  const ProgrammeView v = viewProgramme(record);
  CHECK(v.groups == 3 && v.green[2] == 8 && checkProgramme(v).empty(), "nothing wrong with it: green %.0f", v.groups == 3 ? v.green[2] : -1);
  // the side road's (group 1) arrow: before its red and amber
  const std::vector<ed::Phase> side = withTurnGroup(USUAL, 2, 1, 2, 6);
  CHECK(spelled(side) == "GRR/ARR/RRR/RRY/RRG/RRA/RRR/RYR/RGR/RAR/RRR/YRR/", "the side road's arrow: %s", spelled(side).c_str());
  // a group nobody uses (number 1 of 3) taken for it: the letters there
  const std::vector<ed::Phase> into1 = withTurnGroup({{28, "GRR"}, {3, "ARR"}, {1, "RRR"}, {1, "RRY"}, {18, "RRG"}, {3, "RRA"}, {1, "RRR"}, {1, "YRR"}}, 3, 0, 1, 8);
  CHECK(spelled(into1) == "GRR/ARR/RRR/RRY/RRG/RRA/RRR/RYR/RGR/RAR/RRR/YRR/", "into a free group: %s", spelled(into1).c_str());
  // taken out again: the programme as it was (the last group: its letters go; the arrow's time goes)
  CHECK(spelled(withoutGroup(with, 3, 2)) == spelled(USUAL), "the last group out: %s", spelled(withoutGroup(with, 3, 2)).c_str());
  const std::vector<ed::Phase> red1 = withoutGroup(into1, 3, 1);
  CHECK(spelled(red1) == "GRR/ARR/RRR/RRY/RRG/RRA/RRR/YRR/" && red1.size() == 8, "a group in the middle: red everywhere, its time gone: %s", spelled(red1).c_str());
  double back = 0;
  for (const ed::Phase& p : withoutGroup(with, 3, 2)) back += p.d;
  CHECK(back == 56, "the cycle as before: %.0f", back);
}

/** wait until the editor has put everything into the world */
void settle(Editor& ed) { plat::native::wait(ed.settled()); }

void editing() {
  edtest::forgetDevice();
  plat::native::savedFiles.clear();
  patch::PatchStore store;
  {
    TownMap m;
    Editor ed(m.host(&store));
    World& w = m.map->world;
    const int mid = m.town.node(1, 1);
    const Node* n = w.nodes[mid];
    CHECK(n && n->sc == 0 && n->arms.size() == 3, "a T with lights");
    if (!n) return;
    // the approach from the east: it turns left into the side road
    Lane* east = laneTo(m, 2, 1, 1, 1);
    Lane* west = laneTo(m, 0, 1, 1, 1);
    CHECK(east && west, "the main road's lanes into the junction");
    if (!east || !west) return;
    const int eastArm = east->armTo->idx;
    CHECK(turnsWithSignal(w, *east->armTo) == ((1 << TURN_STRAIGHT) | (1 << TURN_LEFT)), "from the east: straight on and left (%d)", turnsWithSignal(w, *east->armTo));
    CHECK(turnsWithSignal(w, *west->armTo) == ((1 << TURN_STRAIGHT) | (1 << TURN_RIGHT)), "from the west: straight on and right");
    CHECK(freeGroup(w, 0, USUAL, 2) == 2, "a new group for an arrow");
    // before: the left turn from the east gives way to who comes from the west – they share the main road's green
    m.lanes->resolveNode(mid);
    CHECK(yieldsTo(outOf(east, TURN_LEFT), outOf(west, TURN_STRAIGHT)) == 1, "left gives way to the oncoming traffic");

    CHECK(!ed.setTurnSignal(mid, eastArm, TURN_LEFT, true), "only with the lights selected");
    CHECK(ed.selectSignal(0), "the lights selected");
    CHECK(!ed.setTurnSignal(mid, eastArm, TURN_RIGHT, true), "no arrow for a turn there is not");
    CHECK(!ed.setTurnSignal(mid, eastArm, TURN_LEFT, false), "none to take away");
    const size_t steps = ed.session.cursor;
    CHECK(ed.setTurnSignal(mid, eastArm, TURN_LEFT, true), "a left arrow for the approach from the east");
    CHECK(ed.session.cursor == steps + 1 && ed.session.steps.back().ops.size() == 2, "one step, two operations");
    if (ed.session.steps.size() > steps) {
      const Step& s = ed.session.steps.back();
      CHECK(s.ops[0].t.k == "signal" && s.ops[0].v.at("groups").asNum() == 3 && s.ops[0].was.at("groups").asNum() == 2 && s.ops[0].v.at("phases").array.size() == 12, "the controller: three groups, twelve phases");
      CHECK(s.ops[1].t.k == "node" && s.ops[1].v.at("arms").array.size() == 3, "the junction's arms");
    }
    settle(ed);
    n = w.nodes[mid];
    const Arm* arm = n ? n->arms[static_cast<size_t>(eastArm)] : nullptr;
    CHECK(arm && arm->turnLamp[TURN_LEFT] == 2 && arm->turnSg[TURN_LEFT] == 2 && arm->turnLamp[TURN_UTURN] == 2 && arm->turnLamp[TURN_STRAIGHT] == -1 && arm->groupFor(TURN_STRAIGHT) == 0 && arm->groupFor(TURN_LEFT) == 2,
          "the world's junction: the left turn by group 3, straight on by the main road's");
    CHECK(m.record().groups == 3 && m.record().phases.size() == 12, "the world's controller: %d groups", m.record().groups);
    CHECK(ed.selected && ed.selected->kind == "signal" && groupsOf(ed.selected->record) == 3, "the lights still selected, with three groups");
    {
      const ArmJson rec = armRecord(*arm);
      CHECK(rec.tg && rec.tg->size() == 3 && (*rec.tg)[1] == 2 && (*rec.tg)[0] == -1, "the arm's record says it");
      const std::vector<SignalArm> arms = signalArms(w, 0);
      int turns = 0;
      for (const SignalArm& a : arms) turns += a.turn == TURN_LEFT && a.group == 2 && std::abs(a.bearing - 90) < 1 ? 1 : 0;
      CHECK(arms.size() == 4 && turns == 1, "the approaches: the left arrow from the east too (%zu)", arms.size());
    }
    // the lights run it
    m.signals->reread(0);
    m.signals->update(0.01);
    CHECK(m.signals->get(0, 2) == SIG_RED && m.signals->get(0, 0) == SIG_GREEN, "the main road green, the arrow red");
    // the lanes: protected – never green together with the oncoming traffic, nobody gives way
    east = laneTo(m, 2, 1, 1, 1);
    west = laneTo(m, 0, 1, 1, 1);
    m.lanes->unresolve(mid);
    m.lanes->resolveNode(mid);
    CHECK(yieldsTo(outOf(east, TURN_LEFT), outOf(west, TURN_STRAIGHT)) == 0, "the left turn on its arrow gives way to nobody");
    CHECK(greenTogether(&m.record(), 0, 1) == false && greenTogether(&m.record(), 0, 0) && !greenTogether(&m.record(), 0, 2), "groups green together");

    // undone, done again
    CHECK(ed.undo(), "undone");
    settle(ed);
    n = w.nodes[mid];
    CHECK(n && !n->arms[static_cast<size_t>(eastArm)]->turnLamps() && m.record().groups == 2 && m.record().phases.size() == 8, "no arrow, two groups again");
    CHECK(ed.redo(), "done again");
    settle(ed);
    n = w.nodes[mid];
    CHECK(n && n->arms[static_cast<size_t>(eastArm)]->turnLamp[TURN_LEFT] == 2 && m.record().groups == 3, "the arrow again");

    // the screen: each approach with its turns as buttons
    {
      ProgrammeHost host;
      host.editor = &ed;
      host.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
      ProgrammePanel panel(host);
      const El into = dom::el("div");
      dom::body().append(into);
      const auto draw = [&] {
        settle(ed);
        into.replaceChildren();
        if (ed.selected) panel.draw(into, *ed.selected);
      };
      ed.selectSignal(0);
      draw();
      // (the junction was made anew by undo and redo: its lanes as they are now)
      west = laneTo(m, 0, 1, 1, 1);
      const int westArm = west ? west->armTo->idx : -1;
      const std::vector<El> rows = into.querySelectorAll(".ed-sig-rows .ed-sig-row");
      CHECK(rows.size() == 3 && rows[2].querySelector(".ed-sig-turn"), "a row for the arrow, with its turn: %zu", rows.size());
      const std::vector<El> appr = into.querySelectorAll(".ed-sig-turns");
      CHECK(appr.size() == 3, "three approaches with turns: %zu", appr.size());
      // (v24-fix3: each approach said by its road's name, or where it comes from – not by a bare number)
      for (const El& r : appr) {
        const std::string said = wordsOf(r.querySelector(".ed-sig-name"));
        CHECK(!said.empty() && said.find_first_not_of("0123456789 ") != std::string::npos, "an approach said only as \"%s\"", said.c_str());
        if (r.dataset("arm") == std::to_string(eastArm) && said.rfind("From the", 0) == 0) CHECK(said == "From the east", "the eastern approach: %s", said.c_str());
      }
      El left, right;
      for (const El& r : appr)
        for (const El& b : r.querySelectorAll(".ed-sig-turn-btn")) {
          if (r.dataset("arm") == std::to_string(eastArm) && b.dataset("turn") == "1") left = b;
          if (r.dataset("arm") == std::to_string(westArm) && b.dataset("turn") == "2") right = b;
        }
      CHECK(left && left.getAttribute("aria-pressed") == "true" && wordsOf(left) == "Left", "the east's left: pressed");
      CHECK(right && right.getAttribute("aria-pressed") == "false" && wordsOf(right) == "Right", "the west's right: not");
      CHECK(wordsOf(into).find("Arrow signals for turns") != std::string::npos, "the heading");
      // the west's right arrow too, by the screen: group 4
      if (right) right.click();
      draw();
      n = w.nodes[mid];
      CHECK(n && westArm >= 0 && n->arms[static_cast<size_t>(westArm)]->turnLamp[TURN_RIGHT] == 3 && m.record().groups == 4 && m.record().phases.size() == 16, "the west's right arrow: group 4 (%d groups)", m.record().groups);
      CHECK(ed.session.steps.back().label == "ed.step.turnSignal", "its step");
      // and taken away again by the screen
      for (const El& r : into.querySelectorAll(".ed-sig-turns"))
        for (const El& b : r.querySelectorAll(".ed-sig-turn-btn"))
          if (r.dataset("arm") == std::to_string(westArm) && b.dataset("turn") == "2") b.click();
      draw();
      n = w.nodes[mid];
      CHECK(n && westArm >= 0 && !n->arms[static_cast<size_t>(westArm)]->turnLamps() && m.record().groups == 3 && m.record().phases.size() == 12, "taken away: three groups, twelve phases");
      into.remove();
    }

    // Done: the patch has both operations
    const std::optional<Finished> f = ed.finish("Left arrow", false);
    CHECK(f && f->doc->ops.size() >= 2, "the patch");
  }
  // the map loaded again with the patch: the junction and the lights have the arrow
  {
    TownMap again(&store);
    const Node* n = again.map->world.nodes[again.town.node(1, 1)];
    bool arrow = false;
    if (n)
      for (const Arm* a : n->arms) arrow = arrow || a->turnLamp[TURN_LEFT] == 2;
    CHECK(arrow && again.record().groups == 3 && again.record().phases.size() == 12, "loaded again: the arrow is there (%d groups)", again.record().groups);
    // "restore the map's programme": the arrow goes with it, in one step
    Editor ed(again.host(&store));
    CHECK(ed.selectSignal(0) && plat::native::wait(ed.restoreSignal()), "restored");
    settle(ed);
    n = again.map->world.nodes[again.town.node(1, 1)];
    bool any = false;
    if (n)
      for (const Arm* a : n->arms) any = any || a->turnLamps();
    CHECK(!any && again.record().groups == 2 && again.record().phases.size() == 8, "the map's programme, no arrow");
  }
  edtest::forgetDevice();
}

void traffic() {
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  World& w = m.map->world;
  const int mid = m.town.node(1, 1);
  const int eastArm = laneTo(m, 2, 1, 1, 1)->armTo->idx;
  CHECK(ed.selectSignal(0) && ed.setTurnSignal(mid, eastArm, TURN_LEFT, true), "the left arrow from the east");
  settle(ed);
  m.signals->reread(0);
  m.lanes->unresolve(mid);
  Lane* east = laneTo(m, 2, 1, 1, 1);
  Lane* west = laneTo(m, 0, 1, 1, 1);
  Connector* left = outOf(east, TURN_LEFT);
  Connector* straight = outOf(west, TURN_STRAIGHT);
  CHECK(left && straight, "the two paths");
  if (!left || !straight) return;

  // the heads: an arrow head beside the main head of the approach from the east, lit as its group
  {
    SignalRenderer heads(w, m.signals.get());
    int arrows = 0;
    for (const HeadSpot& s : heads.spots) arrows += s.turn == TURN_LEFT && s.group == 2 ? 1 : 0;
    CHECK(heads.turnHeadCount() >= 1 && arrows == static_cast<int>(heads.turnHeadCount()), "arrow heads: %zu", heads.turnHeadCount());
    heads.update(*m.signals);
    CHECK(heads.turnLampColour(0, 0) != 0x141414 && heads.turnLampColour(0, 2) == 0x141414, "red while its group is red (%06x)", heads.turnLampColour(0, 0));
  }

  // the main road has just got green; the arrow is red
  const double DT = 1.0 / 30;
  for (int i = 0; i < 4000 && !(m.signals->get(0, 0) == SIG_GREEN && m.signals->age(0, 0) < 0.5); i++) m.signals->update(0.05);
  CHECK(m.signals->get(0, 0) == SIG_GREEN && m.signals->get(0, 2) == SIG_RED, "main road green, arrow red");
  Traffic tr(w, *m.lanes, *m.signals);
  tr.targetCount = 0;
  const PlayerState player{.x = 100, .y = 60, .z = 100, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
  TrafficCar* turner = tr.addCar(*east, east->stopAt - 25);
  TrafficCar* through = tr.addCar(*west, west->stopAt - 25);
  CHECK(turner && through, "two cars");
  if (!turner || !through) return;
  turner->next = left;
  through->next = straight;
  bool throughWent = false, turnerWentOnMain = false, turnerWent = false, turnerOnArrow = false, mainRedWhenTurning = false;
  double waitedAtLine = 0;
  for (int step = 0; step < 30 * 120 && !turnerWent; step++) {
    m.signals->update(DT);
    tr.update(DT, player);
    if (through->conn == straight) throughWent = true;
    if (turner->conn == left) {
      turnerWent = true;
      turnerOnArrow = m.signals->get(0, 2) == SIG_GREEN || m.signals->get(0, 2) == SIG_AMBER;
      mainRedWhenTurning = m.signals->get(0, 0) == SIG_RED || m.signals->get(0, 0) == SIG_RED_AMBER;
      if (m.signals->get(0, 0) == SIG_GREEN && m.signals->get(0, 2) != SIG_GREEN) turnerWentOnMain = true;
    }
    if (!turnerWent && turner->lane == east && turner->v < 0.3 && east->stopAt - turner->s < 12 && m.signals->get(0, 0) == SIG_GREEN) waitedAtLine += DT;
    if (turner->next != left && turner->lane == east) turner->next = left;
  }
  CHECK(throughWent, "the car from the west went straight through on the main road's green");
  CHECK(waitedAtLine > 5, "the car turning left waited at its line while the main road had green (%.1f s)", waitedAtLine);
  CHECK(turnerWent && turnerOnArrow && !turnerWentOnMain, "… and turned on its arrow");
  CHECK(mainRedWhenTurning, "the main road had red then");
  edtest::forgetDevice();
}

// --- the rule monitor ---------------------------------------------------------------------------------------------

/** a place along a path for the instructor: (x, y, z) and the heading */
struct At {
  double x = 0, y = 0, z = 0, tx = 0, tz = 1;
};

/** Drive along places given by `where(d)` from `from` to `to` metres at 6 m/s under the eyes of the instructor; the violations' ids. */
std::vector<std::string> drive(World& world, LaneGraph& lanes, SignalSystem& signals, const std::function<At(double d)>& where, double from, double to, int indicator) {
  Traffic traffic(world, lanes, signals);
  traffic.targetCount = 0;
  RuleMonitor rules(world, lanes, signals, traffic);
  const double DT = 1.0 / 30, speed = 6;
  for (double d = from; d < to; d += speed * DT) {
    const At a = where(d);
    PlayerSnapshot snap;
    snap.x = a.x;
    snap.y = a.y;
    snap.z = a.z;
    snap.yaw = std::atan2(-a.tx, -a.tz);
    snap.speed = speed;
    snap.indicator = indicator;
    snap.hazard = false;
    snap.lookYaw = indicator != 0 && d - from > 4 && d - from < 16 ? (indicator > 0 ? -1.3 : 1.3) : 0;
    snap.seatbelt = true;
    snap.handbrake = 0;
    snap.stalled = false;
    snap.hitScenery = 0;
    snap.length = 4.3;
    rules.update(DT, snap, {});
    signals.update(DT);
  }
  std::vector<std::string> out;
  for (const Violation& v : rules.log) out.push_back(v.id);
  return out;
}

bool has(const std::vector<std::string>& list, const std::string& id) {
  for (const std::string& s : list)
    if (s == id) return true;
  return false;
}

std::string joined(const std::vector<std::string>& list) {
  std::string out;
  for (const std::string& s : list) out += (out.empty() ? "" : ", ") + s;
  return out;
}

At onPath(const Lane& lane, const Connector* c, double d) {
  PolySample p;
  if (d <= lane.len || !c) lanePoint(lane, std::min(d, lane.len), p);
  else samplePolyline(c->pl, std::min(d - lane.len, c->len), p);
  return At{p.x, p.y, p.z, p.tx, p.tz};
}

void rulesOnArrows() {
  // the T of the test town, the approach from the east with its own light for turning left (group 3)
  TownOptions o;
  o.cols = 3;
  o.rows = 3;
  o.lights = {{1, 1}};
  o.missing = {{1, 0, 1, 1}};
  Town town = makeTown(o);
  World& w = *town.world;
  SignalControllerJson& c = *w.signals[0];
  const std::vector<ed::Phase> with = withTurnGroup(USUAL, 2, 0, 2, 8);
  c.groups = 3;
  c.phases.clear();
  for (const ed::Phase& p : with) c.phases.push_back(SignalPhaseJson{p.d, p.s});
  Node& n = *w.nodes[town.node(1, 1)];
  const LaneGraph::EdgeLanes& el = *town.lanes->edgeLanes[town.street(2, 1, 1, 1)];
  Lane* east = nullptr;
  for (Lane* l : el.fwd)
    if (l->to == &n) east = l;
  for (Lane* l : el.back)
    if (l->to == &n) east = l;
  CHECK(east, "the lane from the east");
  if (!east) return;
  Arm& arm = *east->armTo;
  arm.turnLamp[TURN_LEFT] = arm.turnSg[TURN_LEFT] = arm.turnLamp[TURN_UTURN] = arm.turnSg[TURN_UTURN] = 2;
  Connector* left = outOf(east, TURN_LEFT);
  Connector* straight = outOf(east, TURN_STRAIGHT);
  CHECK(left && straight, "both ways");
  if (!left || !straight) return;
  {
    SignalSystem signals(w.signals);
    signals.update(0.01);
    CHECK(signals.get(0, 0) == SIG_GREEN && signals.get(0, 2) == SIG_RED, "main green, arrow red");
    const std::vector<std::string> v = drive(w, *town.lanes, signals, [&](double d) { return onPath(*east, straight, d); }, east->stopAt - 30, east->len + straight->len + 10, 0);
    CHECK(!has(v, "redLight"), "straight on, on the main green: no red light (%s)", joined(v).c_str());
  }
  {
    SignalSystem signals(w.signals);
    signals.update(0.01);
    const std::vector<std::string> v = drive(w, *town.lanes, signals, [&](double d) { return onPath(*east, left, d); }, east->stopAt - 30, east->len + left->len, -1);
    CHECK(has(v, "redLight"), "left on the main green, its arrow red: through a red light (%s)", joined(v).c_str());
  }
  {
    // on the arrow's green: fine
    SignalSystem signals(w.signals);
    signals.update(0.01);
    for (int i = 0; i < 4000 && !(signals.get(0, 2) == SIG_GREEN && signals.age(0, 2) < 0.5); i++) signals.update(0.05);
    // (the car arrives at its line two seconds into the arrow's green: back to where it starts)
    const std::vector<std::string> v = drive(w, *town.lanes, signals, [&](double d) { return onPath(*east, left, d); }, east->stopAt - 12, east->len + left->len, -1);
    CHECK(!has(v, "redLight"), "left on its arrow: no red light (%s)", joined(v).c_str());
  }
}

void solidLanes() {
  // a street of two lanes each way: the street west of the middle
  TownOptions o;
  o.cols = 3;
  o.rows = 3;
  o.wide = {{0, 1, 1, 1}};
  Town town = makeTown(o);
  World& w = *town.world;
  Edge& e = *w.edges[town.street(0, 1, 1, 1)];
  const LaneGraph::EdgeLanes& el = *town.lanes->edgeLanes[e.id];
  CHECK(el.fwd.size() == 2, "two lanes a way: %zu", el.fwd.size());
  if (el.fwd.size() != 2) return;
  Lane& a = *el.fwd[0];
  Lane& b = *el.fwd[1];
  // from the right lane over into the left one in the middle of the street
  const auto across = [&](double d) {
    PolySample p, q;
    lanePoint(a, d, p);
    lanePoint(b, d, q);
    const double k = std::max(0.0, std::min(1.0, (d - a.len / 2 + 6) / 12));
    return At{p.x + (q.x - p.x) * k, p.y, p.z + (q.z - p.z) * k, p.tx, p.tz};
  };
  SignalSystem signals(w.signals);
  const std::vector<std::string> broken = drive(w, *town.lanes, signals, across, 10, a.len - 10, 0);
  CHECK(!has(broken, "solidLane"), "over a broken line: nothing (%s)", joined(broken).c_str());
  e.flags |= EF_SOLID_LANES;
  const std::vector<std::string> solid = drive(w, *town.lanes, signals, across, 10, a.len - 10, 0);
  CHECK(has(solid, "solidLane"), "over the solid line: reported (%s)", joined(solid).c_str());
}

void solidLanesInEditor() {
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  World& w = m.map->world;
  Edge* e = w.edges[m.town.street(0, 1, 1, 1)];
  CHECK(e && !(e->flags & EF_SOLID_LANES), "a road without them");
  if (!e) return;
  ed.select(edgeThing(*e, 50, 0, 100));
  CHECK(ed.selected && ed.selected->kind == "edge" && ed.selected->record.at("f&4096").asNum() == 0, "the road's record says none");
  bool listed = false;
  for (const Property& p : propertiesOf("edge")) listed = listed || p.key == "f&4096";
  CHECK(listed, "the road's inspector has the switch");
  CHECK(ed.set("f&4096", Json(1)), "switched on");
  settle(ed);
  e = w.edges[m.town.street(0, 1, 1, 1)];
  CHECK(e && (e->flags & EF_SOLID_LANES), "the world's road has them");
  CHECK(ed.undo(), "undone");
  settle(ed);
  e = w.edges[m.town.street(0, 1, 1, 1)];
  CHECK(e && !(e->flags & EF_SOLID_LANES), "none again");
  edtest::forgetDevice();
}

}  // namespace

int main() {
  model();
  editing();
  traffic();
  rulesOnArrows();
  solidLanes();
  solidLanesInEditor();
  edtest::forgetDevice();
  if (failures) {
    std::printf("editor_signal_turns_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_signal_turns_test: ok\n");
  return 0;
}
