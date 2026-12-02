// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Traffic lights in the editor (lane C, S4 – src/editor/tools/signal*, src/ui/editor/programme*,
 * docs/EDITOR.md 5.6), on the test town with one junction with lights, served as a map in pieces:
 *
 *  - the model: what kind a phase is, the timeline's rows, a group's green and the people's time,
 *    every change of the list of phases, what is wrong with a programme;
 *  - the patch: a `set` on a controller with the editor's members (out, nf, nt, ga) reaches the record;
 *  - the editor: the controller selected, its programme changed – the world's record and the running
 *    lights follow –, undo, several members in one step, "restore the map's programme", Done and the
 *    map loaded again with the patch;
 *  - the lights: a group's green-arrow plate taken away or put up wherever possible; out of order
 *    never / more often; switched off by the hour;
 *  - the screen: the timeline and every control, pressed through the in-memory page.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/signal.h"
#include "editor_place.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "sim/arrows.h"
#include "sim/signals.h"
#include "editor_townmap.h"
#include "ui/editor/programme.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using dom::El;
using edtest::BUILT;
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

Json recordOf(const std::vector<Phase>& phases, int groups) {
  Json r = Json::makeObject();
  r.set("groups", Json(groups));
  r.set("phases", phasesJson(phases));
  r.set("off", Json(12));
  return r;
}

const std::vector<Phase> USUAL = {{28, "GR"}, {3, "AR"}, {1, "RR"}, {1, "RY"}, {18, "RG"}, {3, "RA"}, {1, "RR"}, {1, "YR"}};

void model() {
  CHECK(phaseKind("GR") == PhaseKind::Green && phaseKind("AR") == PhaseKind::Amber && phaseKind("RY") == PhaseKind::RedAmber && phaseKind("RR") == PhaseKind::AllRed && phaseKind("AY") == PhaseKind::Amber, "the kinds");
  const ProgrammeView v = viewProgramme(recordOf(USUAL, 2));
  CHECK(v.cycle == 56 && v.offset == 12 && v.groups == 2 && v.phases.size() == 8 && !v.ped, "the view: cycle %.0f", v.cycle);
  CHECK(v.kinds[0] == PhaseKind::Green && v.kinds[1] == PhaseKind::Amber && v.kinds[2] == PhaseKind::AllRed && v.kinds[3] == PhaseKind::RedAmber, "its phases' kinds");
  // group 1: green 28, amber 3, red 1+1+18+3+1 = 24, red-amber 1
  CHECK(v.rows[0].size() == 4 && v.rows[0][0].state == 'G' && v.rows[0][0].len == 28 && v.rows[0][2].state == 'R' && v.rows[0][2].len == 24 && v.rows[0][2].from == 31 && v.rows[0][3].state == 'Y', "the first group's row: %zu runs", v.rows[0].size());
  // group 2: red 28+3+1 = 32 at the beginning and 1+1 at the end – one red of 34 round the cycle
  CHECK(v.rows[1].size() == 5 && v.rows[1][0].state == 'R' && v.rows[1][0].len == 32 && v.rows[1].back().state == 'R' && v.rows[1].back().len == 2, "the second group's row: %zu runs", v.rows[1].size());
  CHECK(v.green[0] == 28 && v.green[1] == 18 && v.walk[0] == 22.5 && v.walk[1] == 32.5, "green and the people's time: %.1f %.1f", v.walk[0], v.walk[1]);
  CHECK(checkProgramme(v).empty(), "nothing wrong with the usual programme");
  CHECK(letterAt(Phase{5, "G"}, 3) == 'G' && letterAt(Phase{5, ""}, 0) == 'R' && groupsOf(recordOf({{5, "GRR"}}, 2)) == 3, "letters beyond the list; groups by the longest phase");

  std::vector<Phase> p = USUAL;
  CHECK(setPhaseDuration(p, 0, 35) && p[0].d == 35 && !setPhaseDuration(p, 0, 35) && setPhaseDuration(p, 1, 0) && p[1].d == PHASE_MIN && setPhaseDuration(p, 0, 999) && p[0].d == PHASE_MAX && !setPhaseDuration(p, 99, 5), "durations, within their limits");
  CHECK(cyclePhaseLetter(p, 2, 1, 2) && p[2].s == "RY" && cyclePhaseLetter(p, 2, 1, 2) && p[2].s == "RG" && cyclePhaseLetter(p, 2, 1, 2) && p[2].s == "RA" && cyclePhaseLetter(p, 2, 1, 2) && p[2].s == "RR", "a tap goes round the colours");
  CHECK(setPhaseLetter(p, 2, 0, 'O', 2) && p[2].s == "OR" && !setPhaseLetter(p, 2, 0, 'X', 2) && !setPhaseLetter(p, 2, 5, 'G', 2), "a letter set; none that is none");
  p = USUAL;
  CHECK(movePhase(p, 1, -1) && p[0].s == "AR" && p[1].s == "GR" && !movePhase(p, 0, -1) && !movePhase(p, 7, 1) && movePhase(p, 0, 1), "the order");
  CHECK(addPhase(p, 0) && p.size() == 9 && p[1].s == p[0].s && removePhase(p, 1) && p.size() == 8, "a copy, and away again");
  std::vector<Phase> one = {{5, "G"}};
  CHECK(!removePhase(one, 0), "the last phase stays");
  p = USUAL;
  CHECK(*kindDuration(p, PhaseKind::Amber) == 3 && setKindDuration(p, PhaseKind::Amber, 4) && p[1].d == 4 && p[5].d == 4 && p[0].d == 28 && !setKindDuration(p, PhaseKind::Amber, 4), "every amber at once");
  p[5].d = 5;
  CHECK(std::isnan(*kindDuration(p, PhaseKind::Amber)) && !kindDuration({{5, "G"}}, PhaseKind::Amber), "not all the same; none of the kind");
  // what is wrong
  p = USUAL;
  p[1].d = 2;
  p[4].s = "RR";
  p[5].s = "RR";
  std::vector<ProgrammeFinding> f = checkProgramme(viewProgramme(recordOf(p, 2)));
  bool amber = false, never = false;
  for (const ProgrammeFinding& x : f) {
    amber = amber || (x.what == "amberShort" && x.phase == 1);
    never = never || (x.what == "neverGreen" && x.group == 1);
  }
  CHECK(amber && never, "amber too short, a group never green (%zu findings)", f.size());
  f = checkProgramme(viewProgramme(recordOf({{20, "GR"}, {20, "RG"}}, 2)));
  CHECK(f.size() == 2 && f[0].what == "noAmber" && f[0].group == 0 && f[1].group == 1, "green to red without amber");
  CHECK(checkProgramme(viewProgramme(recordOf({}, 2))).size() == 1, "no phases");
}

void applier() {
  // the editor's members of a controller, set by a patch as the map loads
  edtest::forgetDevice();
  patch::PatchStore store;
  patch::PatchDoc d;
  d.id = "p-signal00000001";
  d.base.push_back(patch::Base{"", BUILT, ""});
  patch::Op o;
  o.op = "set";
  o.t.k = "signal";
  o.t.n = 0;
  o.t.at = {100, 100};
  Json::parse("{\"out\":0,\"nf\":23,\"nt\":5,\"ga\":[1,0],\"off\":7,\"phases\":[{\"d\":30,\"s\":\"GR\"},{\"d\":30,\"s\":\"RG\"}]}", o.v);
  d.ops.push_back(o);
  patch::describe(d);
  store.put(d, "");
  TownMap m(&store);
  const SignalControllerJson& c = m.record();
  CHECK(c.out && *c.out == 0 && c.nf && *c.nf == 23 && c.nt && *c.nt == 5 && c.ga && c.ga->size() == 2 && (*c.ga)[0] == 1 && c.off == 7 && c.phases.size() == 2, "the record as the patch leaves it");
  CHECK(m.set->count(patch::OpState::Applied) == 1, "applied: %s", m.set->reportText().c_str());
  // a record the editor never touched says nothing of them
  edtest::forgetDevice();
  TownMap plain;
  CHECK(!plain.record().out && !plain.record().ga && jsonText(plain.record()).find("\"out\"") == std::string::npos, "the map's own record has none of them");
}

void editing() {
  edtest::forgetDevice();
  plat::native::savedFiles.clear();
  patch::PatchStore store;
  std::string id;
  {
    TownMap m;
    Editor ed(m.host(&store));
    CHECK(!ed.selectSignalNear(5, 5, 30) && ed.selectSignalNear(108, 96, 30), "the lights of the junction near a place");
    CHECK(ed.selected && ed.selected->kind == "signal" && ed.selected->ref.n == 0 && ed.selected->editable() && ed.selected->x == 100 && ed.selected->z == 100, "selected as a thing");
    CHECK(phasesOf(ed.selected->record).size() == 8 && groupsOf(ed.selected->record) == 2, "its record is the controller's");
    const std::vector<SignalArm> arms = signalArms(m.map->world, 0);
    CHECK(arms.size() == 3 && arms[0].group == 0 && arms[2].group == 1, "its approaches: %zu", arms.size());
    // (east–west is the main road: bearings 90 and 270; the side road comes from the south: 180)
    CHECK(arms.size() == 3 && std::abs(arms[0].bearing - 90) < 1 && std::abs(arms[1].bearing - 270) < 1 && std::abs(arms[2].bearing - 180) < 1, "their bearings: %.0f %.0f %.0f", arms.size() > 0 ? arms[0].bearing : -1, arms.size() > 1 ? arms[1].bearing : -1, arms.size() > 2 ? arms[2].bearing : -1);

    // the first green ten seconds longer: the world's record and the running lights follow
    std::vector<Phase> p = phasesOf(ed.selected->record);
    setPhaseDuration(p, 0, 38);
    CHECK(ed.set("phases", phasesJson(p)), "the programme set");
    CHECK(phasesOf(ed.selected->record)[0].d == 38, "shown at once");
    plat::native::wait(ed.settled());
    CHECK(m.record().phases[0].d == 38 && ed.netBusy == 0, "the world's record has it: %.0f", m.record().phases[0].d);
    m.signals->update(0);
    CHECK(m.signals->get(0, 0) == SIG_GREEN, "green at the start");
    m.signals->update(33);
    CHECK(m.signals->get(0, 0) == SIG_GREEN, "still green after 33 s (it was 28 long)");
    CHECK(std::abs(m.signals->cycleTime(0) - 33) < 1e-6, "where the programme stands: %.1f", m.signals->cycleTime(0));
    m.signals->update(6);
    CHECK(m.signals->get(0, 0) == SIG_AMBER, "amber after 39 s");
    CHECK(ed.undo(), "undone");
    plat::native::wait(ed.settled());
    CHECK(m.record().phases[0].d == 28 && ed.selected && ed.selected->kind == "signal" && phasesOf(ed.selected->record)[0].d == 28, "the map's programme again, the lights still selected");
    CHECK(ed.redo(), "done again");
    plat::native::wait(ed.settled());
    CHECK(m.record().phases[0].d == 38, "38 s again");

    // several members in one step
    Json night = Json::makeObject();
    night.set("nf", Json(22));
    night.set("nt", Json(6));
    const size_t steps = ed.session.cursor;
    CHECK(ed.setMembers(night) && ed.session.cursor == steps + 1 && ed.session.steps.back().ops.size() == 1, "two members, one step, one operation");
    CHECK(ed.set("out", Json(0)) && ed.set("off", Json(9)), "never out of order; another offset");
    Json plates = Json::makeArray();
    plates.push(Json(1));
    plates.push(Json(0));
    CHECK(ed.set("ga", plates), "no green arrow for the first group");
    plat::native::wait(ed.settled());
    const SignalControllerJson& c = m.record();
    CHECK(c.nf && *c.nf == 22 && c.nt && *c.nt == 6 && c.out && *c.out == 0 && c.off == 9 && c.ga && (*c.ga)[0] == 1, "all of it in the world's record");

    // Done: one `set` on the controller
    const std::optional<Finished> f = ed.finish("Longer green", false);
    CHECK(f && f->doc->ops.size() == 1 && f->doc->ops[0].op == "set" && f->doc->ops[0].t.k == "signal" && f->doc->ops[0].was.at("off").number == 0, "the patch: one operation with what was");
    if (f) {
      id = f->doc->id;
      bool net = false;
      for (const std::string& n : f->doc->needs) net = net || n == "net";
      CHECK(net && f->doc->chunks.size() == 1 && f->doc->chunks[0] == m.chunkKey, "it names the chunk it acts in");
    }

    // back to what the map's file says – as one step that can be undone
    CHECK(ed.selectSignal(0) && plat::native::wait(ed.restoreSignal()), "restore the map's programme");
    plat::native::wait(ed.settled());
    CHECK(m.record().phases[0].d == 28 && !m.record().nf && !m.record().out && !m.record().ga && m.record().off == 0, "the record is the file's again");
    CHECK(!plat::native::wait(ed.restoreSignal()), "nothing to restore now");
    ed.undo();
    plat::native::wait(ed.settled());
    CHECK(m.record().phases[0].d == 38 && m.record().nf, "the restoring undone");
  }
  // the map loaded again with the patch
  {
    TownMap again(&store);
    CHECK(again.record().phases[0].d == 38 && again.record().off == 9 && again.record().nf && again.set->count(patch::OpState::Applied) == 1, "loaded again: the programme of the patch");
  }
  edtest::forgetDevice();
}

void lights() {
  edtest::forgetDevice();
  // the green-arrow plate
  {
    TownMap m;
    std::vector<Node*> nodes;
    for (Node* n : m.map->world.nodes)
      if (n) nodes.push_back(n);
    const int usual = markArrows(m.map->world, *m.lanes, *m.signals, nodes, 1);
    CHECK(usual >= 1, "the T-junction's main road gets an arrow: %d", usual);
    m.signals->arrows.clear();
    CHECK(markArrows(m.map->world, *m.lanes, *m.signals, nodes, 0) == 0, "none where the lot says no");
    SignalControllerJson* c = m.map->world.signals[0];
    c->ga = std::vector<int>{2, 2};
    CHECK(markArrows(m.map->world, *m.lanes, *m.signals, nodes, 0) == usual, "\"wherever possible\": against the lot");
    m.signals->arrows.clear();
    c->ga = std::vector<int>{1, 1};
    CHECK(markArrows(m.map->world, *m.lanes, *m.signals, nodes, 1) == 0, "\"none\": no arrow");
  }
  // out of order: by the day's lot, by the record's rate, by the hour
  {
    TownMap m;
    SignalControllerJson* c = m.map->world.signals[0];
    double hour = 12;
    const auto record = [&m](int i) -> const SignalControllerJson* { return m.map->world.signals[i]; };
    const auto out = lightsOutWith(7, 0.5, 0.06, record, [&hour] { return hour; });
    const bool lot = lightsOutBy(7, 0.5)(0);
    CHECK(out(0) == lot, "a record that says nothing: as everywhere");
    c->out = 0;
    CHECK(!out(0), "never");
    c->out = 1000;
    CHECK(out(0), "very often: out");
    // (nobody asked for a share: "as everywhere" is never – but a record that asks for more gets the usual share times its rate)
    const auto quiet = lightsOutWith(7, 0, 0.06, record, nullptr);
    CHECK(quiet(0), "a rate where no share is asked for");
    c->out = std::nullopt;
    CHECK(!quiet(0), "no rate: never");
    c->nf = 23;
    c->nt = 5;
    CHECK(!out(0) || lot, "at noon: on");
    hour = 23.5;
    CHECK(out(0), "half past eleven at night: off");
    hour = 2;
    CHECK(out(0), "two in the morning: off");
    hour = 5;
    CHECK(out(0) == lot, "five o'clock: on again");
    c->nf = 9;
    c->nt = 17;
    hour = 12;
    CHECK(out(0), "hours within one day");
    // the running lights follow when they are asked to look again
    c->nf = 23;
    c->nt = 5;
    c->out = 0;
    hour = 12;
    SignalSystem sys(m.map->world.signals, lightsOutWith(7, 0.5, 0.06, record, [&hour] { return hour; }));
    CHECK(!sys.isDark(0) && sys.refreshDark().empty(), "running at noon");
    hour = 1;
    const std::vector<int> changed = sys.refreshDark();
    CHECK(changed.size() == 1 && changed[0] == 0 && sys.isDark(0) && sys.get(0, 0) == SIG_FLASH, "at one in the morning: flashing amber");
    hour = 8;
    CHECK(sys.refreshDark().size() == 1 && !sys.isDark(0), "in the morning: running again");
    c->out = 1000;
    sys.reread(0);
    CHECK(sys.isDark(0), "the record says \"very often\": read again, out");
  }
}

std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

void screen() {
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  bool running = false;
  ProgrammeHost host;
  host.editor = &ed;
  host.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  host.cycleTime = [&m](int c) { return m.signals->cycleTime(c); };
  host.running = [&running] { return running; };
  host.setRunning = [&running](bool on) { running = on; };
  ProgrammePanel panel(host);
  const El into = dom::el("div");
  dom::body().append(into);
  const auto draw = [&] {
    plat::native::wait(ed.settled());
    into.replaceChildren();
    if (ed.selected) panel.draw(into, *ed.selected);
  };
  ed.selectSignal(0);
  draw();
  // the timeline: a row per group, runs as wide as their seconds
  const std::vector<El> rows = into.querySelectorAll(".ed-sig-rows .ed-sig-row");
  CHECK(rows.size() == 2 && rows[0].dataset("group") == "0", "two rows");
  if (rows.size() == 2) {
    const std::vector<El> runs = rows[0].querySelectorAll(".ed-sig-run");
    CHECK(runs.size() == 4 && runs[0].dataset("state") == "G" && runs[0].style("flex") == "28 0 0" && runs[0].matches(".ed-sig-G") && runs[0].get("title") == "green · 28 s", "the first group's runs: %s", runs.empty() ? "" : runs[0].style("flex").c_str());
    CHECK(rows[0].querySelectorAll(".ed-sig-name .ed-icon").size() == 2 && rows[1].querySelectorAll(".ed-sig-name .ed-icon").size() == 1 && rows[0].querySelector(".ed-sig-name .ed-icon").style("transform") == "rotate(90deg)", "each approach as an arrow turned to where it lies");
  }
  CHECK(into.querySelectorAll(".ed-sig-tick").size() == 6 && wordsOf(into.querySelector(".ed-sig-cycle")) == "Cycle: 56 s", "the scale and the cycle");
  // the mark of now
  m.signals->update(14);
  panel.tick();
  CHECK(!panel.cursor.hidden() && panel.cursor.style("left").find("* 0.25)") != std::string::npos, "the mark at a quarter: %s", panel.cursor.style("left").c_str());
  // the lights run or stand
  El run = into.querySelector(".ed-sig-run-btn");
  CHECK(run && wordsOf(run) == "Let the lights run" && run.getAttribute("aria-pressed") == "false", "the switch");
  run.click();
  CHECK(running, "switched on");

  // the offset
  into.querySelector(".ed-sig-offset .ed-more").click();
  draw();
  CHECK(m.record().off == 1 && wordsOf(into.querySelector(".ed-sig-offset output")) == "1 s", "offset +1");
  into.querySelector(".ed-sig-offset .ed-less").click();
  draw();
  into.querySelector(".ed-sig-offset .ed-less").click();
  draw();
  CHECK(m.record().off == 55, "offset below nought: round the cycle (%.0f)", m.record().off);

  // every amber at once
  const std::vector<El> kinds = into.querySelectorAll(".ed-sig-kind");
  CHECK(kinds.size() == 3 && kinds[0].dataset("kind") == "amber" && wordsOf(kinds[0].querySelector("label")) == "Amber" && wordsOf(kinds[0].querySelector("output")) == "3 s", "the times between the phases");
  kinds[0].querySelector(".ed-more").click();
  draw();
  CHECK(m.record().phases[1].d == 4 && m.record().phases[5].d == 4 && wordsOf(into.querySelector(".ed-sig-cycle")) == "Cycle: 58 s", "both ambers 4 s");

  // one phase: its duration, a group's colour, its place, a copy, away
  std::vector<El> phases = into.querySelectorAll(".ed-sig-phase");
  CHECK(phases.size() == 8 && wordsOf(phases[0].querySelector("label")) == "1 · Green" && phases[1].matches(".ed-sig-is-amber") && wordsOf(phases[0].querySelector("output")) == "28 s", "the phases listed");
  phases[0].querySelector(".ed-more").click();
  draw();
  CHECK(m.record().phases[0].d == 29, "the first green a second longer");
  phases = into.querySelectorAll(".ed-sig-phase");
  std::vector<El> cells = phases[2].querySelectorAll(".ed-sig-cell");
  CHECK(cells.size() == 2 && cells[1].dataset("state") == "R" && cells[1].get("title") == "red" && wordsOf(cells[1]) == "2", "what each group shows");
  cells[1].click();
  draw();
  CHECK(m.record().phases[2].s == "RY", "tapped: red and amber");
  phases = into.querySelectorAll(".ed-sig-phase");
  CHECK(phases[0].querySelector(".ed-up").disabled() && phases[7].querySelector(".ed-down").disabled() && phases[0].querySelector(".ed-up").get("title") == "Earlier", "the ends of the order");
  phases[1].querySelector(".ed-up").click();
  draw();
  CHECK(m.record().phases[0].s == "AR" && m.record().phases[1].s == "GR", "moved up");
  // (green now goes to red without amber: said)
  CHECK(into.querySelector(".ed-finding[data-finding=\"noAmber\"]") && wordsOf(into.querySelector(".ed-finding[data-finding=\"noAmber\"]")) == "Group 1 goes from green to red without amber", "the finding: %s", wordsOf(into.querySelector(".ed-finding")).c_str());
  into.querySelectorAll(".ed-sig-phase")[0].querySelector(".ed-down").click();
  draw();
  CHECK(m.record().phases[0].s == "GR" && !into.querySelector(".ed-finding"), "moved back: nothing wrong");
  into.querySelectorAll(".ed-sig-phase")[0].querySelector(".ed-copy").click();
  draw();
  CHECK(m.record().phases.size() == 9 && m.record().phases[1].s == "GR", "a copy behind it");
  into.querySelectorAll(".ed-sig-phase")[1].querySelector(".ed-gone").click();
  draw();
  CHECK(m.record().phases.size() == 8, "and away");

  // the groups: their green, the people's time, the green-arrow plate
  const std::vector<El> groups = into.querySelectorAll(".ed-sig-group");
  CHECK(groups.size() == 2 && wordsOf(groups[0].querySelector("label")) == "Group 1: green 29 s · people crossing 23.5 s", "the groups' facts: %s", groups.empty() ? "" : wordsOf(groups[0].querySelector("label")).c_str());
  std::vector<El> arrow = groups[1].querySelectorAll(".ed-sig-arrow");
  CHECK(arrow.size() == 3 && arrow[0].matches(".on"), "the plate: as worked out");
  arrow[1].click();
  draw();
  CHECK(m.record().ga && *m.record().ga == std::vector<int>({0, 1}), "none for the second group");
  into.querySelectorAll(".ed-sig-group")[1].querySelectorAll(".ed-sig-arrow")[0].click();
  draw();
  CHECK(!m.record().ga, "all as worked out again: the record says nothing");

  // the pedestrians' button, out of order, the night
  into.querySelector(".ed-sig-ped").click();
  draw();
  CHECK(m.record().ped && into.querySelector(".ed-sig-ped").getAttribute("aria-checked") == "true", "a pedestrian crossing's light");
  into.querySelector(".ed-sig-ped").click();
  draw();
  std::vector<El> rates = into.querySelectorAll(".ed-sig-out .ed-choice");
  CHECK(rates.size() == 4 && rates[1].matches(".on") && wordsOf(rates[0]) == "Never", "out of order: as everywhere");
  rates[0].click();
  draw();
  CHECK(m.record().out && *m.record().out == 0 && into.querySelectorAll(".ed-sig-out .ed-choice")[0].matches(".on"), "never");
  into.querySelectorAll(".ed-sig-out .ed-choice")[1].click();
  draw();
  CHECK(!m.record().out, "as everywhere: the record says nothing");
  CHECK(!into.querySelector(".ed-sig-from"), "no hours while it is not switched off at night");
  const size_t before = ed.session.cursor;
  into.querySelector(".ed-sig-night").click();
  draw();
  CHECK(m.record().nf && *m.record().nf == 23 && *m.record().nt == 5 && ed.session.cursor == before + 1, "switched off at night: both hours in one step");
  CHECK(wordsOf(into.querySelector(".ed-sig-from output")) == "23:00" && wordsOf(into.querySelector(".ed-sig-to output")) == "05:00", "the hours shown");
  into.querySelector(".ed-sig-from .ed-more").click();
  draw();
  CHECK(*m.record().nf == 0 && wordsOf(into.querySelector(".ed-sig-from output")) == "00:00", "an hour later: midnight");
  into.querySelector(".ed-sig-night").click();
  draw();
  CHECK(!m.record().nf && !m.record().nt, "not switched off any more");

  // back to the map's programme
  into.querySelector(".ed-sig-restore").click();
  draw();
  plat::native::wait(plat::sleep(5));
  draw();
  CHECK(m.record().phases[0].d == 28 && m.record().off == 0 && m.record().phases[2].s == "RR", "restored");
  into.remove();
}

}  // namespace

int main() {
  model();
  applier();
  editing();
  lights();
  screen();
  edtest::forgetDevice();
  if (failures) {
    std::printf("editor_signal_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_signal_test: ok\n");
  return 0;
}
