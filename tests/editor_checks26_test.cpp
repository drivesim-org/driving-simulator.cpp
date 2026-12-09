// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The validation's checks of a junction's corners and of its lights' programme (2.6.0, lane x, second pass –
 * editor/validate.h, docs/EDITOR.md 4.8 "validation"), on the test town with lights at its middle junction (a T: the
 * main road east–west is group 0, the side road from the south group 1):
 *
 *  - **signalConflict**: group 1 given green in the main road's green phase – found once (the side road's way crosses
 *    both approaches of the main road), "Red for one of them" gives the side road red there again: the running lights
 *    show it;
 *  - **signalNeverGreen**: the side road red in every phase – found, without a fix (each other approach crosses it);
 *  - **cornersCross**: two kerb lines of the junction made to cross – found at the crossing, "Both corners half as
 *    round" halves the corner's radius in the junction's record, the junction is made anew and the finding goes.
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/signal.h"
#include "editor/validate.h"
#include "editor_townmap.h"
#include "sim/signals.h"

using namespace fs;
using namespace fs::ed;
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

std::vector<const Finding*> ofKind(const Validator& v, const std::string& kind) {
  std::vector<const Finding*> out;
  for (const Finding& f : v.all())
    if (f.kind == kind) out.push_back(&f);
  return out;
}

void lights() {
  std::printf("  the lights' programme\n");
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  Validator v(ed);
  v.update();
  CHECK(ofKind(v, "signalConflict").empty() && ofKind(v, "signalNeverGreen").empty() && ofKind(v, "cornersCross").empty(), "the town as it is has none of them");
  CHECK(ed.selectSignal(0), "the lights selected");
  std::vector<Phase> p = phasesOf(ed.selected->record);
  CHECK(p.size() == 8 && letterAt(p[0], 0) == 'G' && letterAt(p[0], 1) == 'R', "the first phase: green for the main road");
  setPhaseLetter(p, 0, 1, 'G', 2);
  CHECK(ed.set("phases", phasesJson(p)), "the side road green in it too");
  plat::native::wait(ed.settled());
  v.update();
  std::vector<const Finding*> found = ofKind(v, "signalConflict");
  CHECK(found.size() == 1 && found[0]->sc == 0 && found[0]->fixes == std::vector<std::string>{"signalSplit"} && found[0]->index == 1, "found once: the ways cross (%zu)", found.size());
  if (!found.empty()) {
    const std::optional<Thing> t = findingThing(ed, *found[0]);
    CHECK(t && t->kind == "signal" && v.ofThing(*t).size() == 1, "it leads to the lights, whose sheet has it");
    CHECK(fixFinding(ed, *found[0]), "\"Red for one of them\"");
    plat::native::wait(ed.settled());
    CHECK(m.record().phases.size() == 8 && m.record().phases[0].s.size() >= 2 && m.record().phases[0].s[0] == 'G' && m.record().phases[0].s[1] == 'R', "the world's programme: red for the side road there (%s)",
          m.record().phases.empty() ? "-" : m.record().phases[0].s.c_str());
    m.signals->update(0);
    m.signals->update(1);
    CHECK(m.signals->get(0, 0) == SIG_GREEN && m.signals->get(0, 1) != SIG_GREEN, "the running lights: green for the main road only");
    v.update();
    CHECK(ofKind(v, "signalConflict").empty(), "the finding is gone");
  }
  // the side road never green
  CHECK(ed.selectSignal(0), "selected again");
  p = phasesOf(ed.selected->record);
  for (size_t k = 0; k < p.size(); k++) setPhaseLetter(p, k, 1, 'R', 2);
  CHECK(ed.set("phases", phasesJson(p)), "the side road red throughout");
  plat::native::wait(ed.settled());
  v.update();
  found = ofKind(v, "signalNeverGreen");
  CHECK(found.size() == 1 && found[0]->n == 2 && found[0]->fixes.empty(), "found: group 2 is never green – no group it could share a green with (%zu)", found.size());
  CHECK(ed.undo(), "undone");
  plat::native::wait(ed.settled());
  v.update();
  CHECK(ofKind(v, "signalNeverGreen").empty(), "the finding is gone");
  edtest::forgetDevice();
}

void corners() {
  std::printf("  a junction's corners that cross\n");
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  Validator v(ed);
  int id = -1;
  for (const Node* n : m.map->world.allNodes)
    if (std::abs(n->x - 100) < 0.5 && std::abs(n->z - 100) < 0.5) id = n->id;
  CHECK(id >= 0 && ed.selectJunction(id), "the junction with lights");
  CHECK(ed.setCornerRadius(0, 7.5), "its first corner 7.5 m round");
  plat::native::wait(ed.settled());
  Node* n = m.map->world.nodes[id];
  CHECK(n && n->shape && n->shape->corners.size() == 3 && n->fr.size() == 3 && n->fr[0] > 7, "it is (%g)", n && !n->fr.empty() ? n->fr[0] : -1.0);
  v.update();
  CHECK(ofKind(v, "cornersCross").empty(), "corners that do not cross: no finding");
  if (!n || !n->shape || n->shape->corners.size() < 2) return;
  // (the kerbs of two corners made to cross, as corners too round for the angle their roads meet at do)
  n->shape->corners[0].kerb = {99, 99, 101, 101};
  n->shape->corners[1].kerb = {99, 101, 101, 99};
  v.update();
  std::vector<const Finding*> found = ofKind(v, "cornersCross");
  CHECK(found.size() == 1 && std::abs(found[0]->x - 100) < 0.01 && std::abs(found[0]->z - 100) < 0.01 && found[0]->fixes == std::vector<std::string>{"smallerCorners"} && found[0]->n > 7,
        "found where they cross (%zu)", found.size());
  if (!found.empty()) {
    const std::optional<Thing> t = findingThing(ed, *found[0]);
    CHECK(t && t->kind == "node" && v.ofThing(*t).size() == 1, "it leads to the junction, whose sheet has it");
    const size_t steps = ed.session.cursor;
    CHECK(fixFinding(ed, *found[0]) && ed.session.cursor == steps + 1, "\"Both corners half as round\": one step");
    plat::native::wait(ed.settled());
    n = m.map->world.nodes[id];
    CHECK(n && n->fr.size() == 3 && n->fr[0] < 4.5 && n->fr[0] > 3, "the corner is half as round (%g)", n && !n->fr.empty() ? n->fr[0] : -1.0);
    v.update();
    CHECK(ofKind(v, "cornersCross").empty(), "the junction made anew: the finding is gone");
  }
  edtest::forgetDevice();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  lights();
  corners();
  if (failures) {
    std::printf("editor_checks26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_checks26_test: ok\n");
  return 0;
}
