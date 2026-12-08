// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Separate arrow signals per turn in the game (2.4, N5 – docs/EDITOR.md 5.6 "as built (2.4.0)"), on the real map:
 *
 *  - a junction with lights near the start where an approach turns left across the traffic that comes the other way
 *    on the same green: in the editor, on the programme's screen, that approach's "Left" is pressed – the junction
 *    and the running lights have the arrow group at once, and the left turn no longer gives way (it is protected);
 *  - Done: in the drive the heads of the approach have an arrow head beside them;
 *  - the traffic: a car of the traffic that turns left there waits at its line for its arrow while a car coming the
 *    other way goes straight through on the main green – and turns on the arrow, when the other way has red.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

#include "editor/editor.h"
#include "editor/tools/signal.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/actors.h"
#include "render/tiles.h"
#include "sim/pedestrians.h"
#include "sim/signals.h"
#include "sim/vehicle/index.h"
#include "sim/traffic.h"
#include "ui/editor/programme.h"
#include "ui/editor/shell.h"
#include "world/lanes.h"

using namespace fs;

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

void forgetDevice() {
  plat::localStorage().removeItem(ed::SESSION_KEY);
  patch::PatchStore store;
  while (!store.list.empty()) store.remove(store.list[0].id);
}

/** does `c` give way to the path `other` (−1: they do not meet) */
int yieldsTo(const Connector* c, const Connector* other) {
  if (!c || !other) return -1;
  for (const Conflict& k : c->conflicts)
    if (k.other == other) return k.yield ? 1 : 0;
  return -1;
}

/** A junction to try it at: an approach whose left turn gives way to straight-on traffic of the same light from another approach. */
struct Pick {
  const Node* node = nullptr;
  const Arm* from = nullptr;
  Lane* lane = nullptr;
  Connector* left = nullptr;
  const Arm* other = nullptr;
  Lane* otherLane = nullptr;
  Connector* straight = nullptr;
};

Pick pickJunction(World& world, LaneGraph& lanes, double x, double z) {
  Pick best;
  double bestD = 1e18;
  for (const Node* n : world.nodes) {
    if (!n || n->sc < 0 || n->stub || n->dark || n->ctrl != CTRL_SIGNALS || n->arms.size() < 3 || !world.signals[n->sc] || world.signals[n->sc]->ped) continue;
    const double d = std::hypot(n->x - x, n->z - z);
    if (d > 1500 || d >= bestD) continue;
    lanes.resolveNode(n->id);
    for (const Arm* a : n->arms) {
      if (!a->isApproach || a->lamp < 0 || a->turnLamps()) continue;
      for (Lane* l : lanes.lanesInto(*a)) {
        // (a lane with its own way left – a car on it waits without holding up who goes straight on behind it)
        if (l->stopAt < 30) continue;
        for (Connector* c : l->out) {
          if (c->turn != TURN_LEFT) continue;
          for (const Conflict& k : c->conflicts) {
            const Arm* b = k.other->from->armTo;
            if (!k.yield || k.other->turn != TURN_STRAIGHT || b->lamp != a->lamp || b == a || k.other->from->stopAt < 30) continue;
            best = Pick{n, a, l, c, b, k.other->from, k.other};
            bestD = d;
          }
        }
      }
    }
  }
  return best;
}

}  // namespace

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_signal_turns_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
  plat::native::savedFiles.clear();
  {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    dom::native::setRect(ui, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 60;
      game.frame(now);
    };
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
    if (game.state != "drive") return 1;
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    game.settings.editorSave = "device";
    game.vehicle->getModelPosition(game.mpos.data());
    World& world = *game.app.world;
    LaneGraph& lanes = *game.lanes;

    Pick p = pickJunction(world, lanes, game.mpos[0], game.mpos[2]);
    if (!p.node) {
      std::printf("SKIP: no junction with lights round the start where a left turn waits for the other way\n");
      return 0;
    }
    const int nodeId = p.node->id, armIdx = p.from->idx, otherIdx = p.other->idx, sc = p.node->sc, own = p.from->lamp;
    const double jx = p.node->x, jy = p.node->y, jz = p.node->z;
    const int groups0 = world.signals[sc]->groups;
    const size_t phases0 = world.signals[sc]->phases.size();
    std::printf("junction %d (lights %d, %d groups) at %.0f, %.0f: arm %d turns left across arm %d, group %d\n", nodeId, sc, groups0, jx, jz, armIdx, otherIdx, own + 1);
    CHECK(yieldsTo(p.left, p.straight) == 1, "before: the left turn gives way to the other way");

    // --- the editor: the approach's "Left" pressed on the programme's screen ---
    game.enterEditor(jx, jy, jz);
    CHECK(game.state == "edit" && game.editor && game.editorProgramme, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 60; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    CHECK(ed.selectSignal(sc) && ed.selected && ed.selected->kind == "signal", "the lights selected");
    dom::El press;
    for (const dom::El& row : shell.inspector.querySelectorAll(".ed-sig-turns"))
      if (row.dataset("node") == std::to_string(nodeId) && row.dataset("arm") == std::to_string(armIdx))
        for (const dom::El& b : row.querySelectorAll(".ed-sig-turn-btn"))
          if (b.dataset("turn") == "1") press = b;
    CHECK(press && press.textContent() == "Left" && press.getAttribute("aria-pressed") == "false", "the approach's \"Left\" on the screen");
    if (!press) return 1;
    {
      const std::vector<ed::Phase> ph = ed::phasesOf(ed.selected->record);
      const int gs = ed::groupsOf(ed.selected->record);
      const int free = ed::freeGroup(world, sc, ph, gs);
      std::string with;
      for (const ed::Phase& x : ed::withTurnGroup(ph, gs, own, free, 8)) with += x.s + " ";
      std::printf("before: record %s\n  groups %d, free %d, the arm's turn lamps %d %d %d, with the arrow: %s\n", ed.selected->record.stringify().substr(0, 400).c_str(), gs, free, p.from->turnLamp[0], p.from->turnLamp[1], p.from->turnLamp[2], with.c_str());
    }
    press.click();
    for (int i = 0; i < 600 && ed.netBusy > 0; i++) picture();
    plat::native::wait(ed.settled());
    for (int i = 0; i < 30; i++) picture();
    const Node* n = world.nodes[nodeId];
    const Arm* a = n && static_cast<size_t>(armIdx) < n->arms.size() ? n->arms[static_cast<size_t>(armIdx)] : nullptr;
    const int arrow = a ? a->turnLamp[TURN_LEFT] : -1;
    CHECK(arrow >= 0 && a->groupFor(TURN_LEFT) == arrow && a->groupFor(TURN_STRAIGHT) == own, "the junction has the arrow: group %d", arrow + 1);
    CHECK(world.signals[sc] && world.signals[sc]->groups == std::max(groups0, arrow + 1), "the lights have its group: %d", world.signals[sc] ? world.signals[sc]->groups : -1);
    std::printf("in the editor: %d groups, %zu phases; the step: %s\n", world.signals[sc] ? world.signals[sc]->groups : -1, world.signals[sc] ? world.signals[sc]->phases.size() : 0,
                ed.session.steps.empty() ? "" : ed.session.doc(false, "t")->ops.front().v.stringify().substr(0, 300).c_str());
    {
      bool on = false;
      for (const dom::El& row : shell.inspector.querySelectorAll(".ed-sig-turns"))
        if (row.dataset("node") == std::to_string(nodeId) && row.dataset("arm") == std::to_string(armIdx))
          for (const dom::El& b : row.querySelectorAll(".ed-sig-turn-btn"))
            if (b.dataset("turn") == "1") on = b.getAttribute("aria-pressed") == "true";
      CHECK(on, "the screen shows it pressed");
    }
    if (arrow < 0) return 1;

    // Done
    shell.doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive");
    std::printf("after Done: %d groups, %zu phases\n", world.signals[sc] ? world.signals[sc]->groups : -1, world.signals[sc] ? world.signals[sc]->phases.size() : 0);
    for (int i = 0; i < 120; i++) picture();
    std::printf("%s", game.app.patches->reportText().c_str());
    CHECK(world.signals[sc] && world.signals[sc]->groups == std::max(groups0, arrow + 1) && world.signals[sc]->phases.size() == phases0 + 4, "the programme stays in the drive: %d groups, %zu phases", world.signals[sc] ? world.signals[sc]->groups : -1,
          world.signals[sc] ? world.signals[sc]->phases.size() : 0);
    {
      size_t arrows = 0;
      for (const HeadSpot& s : game.signalHeads->spots) arrows += s.controller == sc && s.group == arrow && s.turn == TURN_LEFT ? 1 : 0;
      CHECK(arrows >= 1 && game.signalHeads->turnHeadCount() >= arrows, "the approach's heads have an arrow head beside them: %zu", arrows);
    }

    // the lanes as they are now: the left turn is protected
    n = world.nodes[nodeId];
    a = n->arms[static_cast<size_t>(armIdx)];
    const Arm* b = n->arms[static_cast<size_t>(otherIdx)];
    Lane* lane = nullptr;
    Connector* left = nullptr;
    for (Lane* l : lanes.lanesInto(*a))
      for (Connector* c : l->out)
        if (c->turn == TURN_LEFT && !left) {
          left = c;
          lane = l;
        }
    Lane* otherLane = nullptr;
    Connector* straight = nullptr;
    for (Lane* l : lanes.lanesInto(*b))
      for (Connector* c : l->out)
        if (c->turn == TURN_STRAIGHT && !straight) {
          for (const Conflict& k : c->conflicts)
            if (k.other == left) {
              straight = c;
              otherLane = l;
            }
        }
    CHECK(left && straight, "the two paths again");
    if (!left || !straight) return 1;
    CHECK(yieldsTo(left, straight) == 0, "now: the left turn gives way to nobody – the other way never has green with its arrow");

    // --- the traffic: one car turning left here, one coming the other way straight on ---
    SignalSystem& signals = *game.signals;
    Traffic& traffic = *game.traffic;
    traffic.clear();
    traffic.targetCount = 0;
    for (int i = 0; i < 40000 && !(signals.get(sc, own) == SIG_GREEN && signals.age(sc, own) < 0.5); i++) signals.update(0.05);
    CHECK(signals.get(sc, own) == SIG_GREEN && signals.get(sc, arrow) == SIG_RED, "the approach's green, its arrow red");
    const PlayerState player{.x = jx, .y = jy + 60, .z = jz, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
    TrafficCar* turner = traffic.addCar(*lane, std::max(3.0, lane->stopAt - 25));
    TrafficCar* through = traffic.addCar(*otherLane, std::max(3.0, otherLane->stopAt - 25));
    CHECK(turner && through, "two cars");
    if (!turner || !through) return 1;
    turner->next = left;
    through->next = straight;
    const double DT = 1.0 / 30;
    bool throughWent = false, turnerWent = false, onArrow = false, onMain = false, otherRed = false;
    double waited = 0;
    for (int step = 0; step < 30 * 300 && !turnerWent; step++) {
      signals.update(DT);
      traffic.update(DT, player);
      if (through->conn == straight) throughWent = true;
      if (turner->conn == left) {
        turnerWent = true;
        onArrow = signals.get(sc, arrow) == SIG_GREEN || signals.get(sc, arrow) == SIG_AMBER;
        onMain = signals.get(sc, arrow) != SIG_GREEN && signals.get(sc, own) == SIG_GREEN;
        otherRed = signals.get(sc, b->lamp) != SIG_GREEN;
      }
      if (!turnerWent && turner->lane == lane && turner->v < 0.3 && lane->stopAt - turner->s < 15 && signals.get(sc, own) == SIG_GREEN) waited += DT;
      // (what holds it, once, while its arrow is green)
      static bool told = false;
      if (!told && !turnerWent && turner->lane == lane && turner->v < 0.1 && signals.get(sc, arrow) == SIG_GREEN && signals.age(sc, arrow) > 4) {
        told = true;
        int people = 0;
        if (traffic.crowd)
          for (const Walker* w2 : traffic.crowd->near(jx, jz, 25)) people += w2 ? 1 : 0;
        std::printf("its arrow green for 4 s and it stands: %d people within 25 m; cars on the junction's paths:", people);
        for (const Connector* c2 : lanes.pathsThrough(*world.nodes[nodeId])) {
          const std::vector<TrafficCar*>* on = traffic.carsOnConn(*c2);
          if (on && !on->empty()) std::printf(" %d", c2->id);
        }
        std::printf("\n");
      }
      if (turner->lane == lane && turner->next != left) turner->next = left;
      if (through->lane == otherLane && through->next != straight) through->next = straight;
    }
    std::printf("waited %.1f s on the approach's green; went straight on: %d; turned: %d\n", waited, throughWent, turnerWent);
    if (!turnerWent) {
      std::printf("the programme:");
      for (const SignalPhaseJson& ph : world.signals[sc]->phases) std::printf(" %s/%.0f", ph.s.c_str(), ph.d);
      std::printf("\nthe car: lane %d s %.1f of %.1f (line %.1f), v %.2f, next %s\n", turner->lane ? turner->lane->id : -1, turner->s, turner->lane ? turner->lane->len : 0.0, lane->stopAt, turner->v,
                  turner->next == left ? "left" : turner->next ? "other" : "none");
    }
    CHECK(throughWent, "the car coming the other way went straight through on the main green");
    CHECK(waited > 4, "the car turning left waited at its line for its arrow while the approach had green (%.1f s)", waited);
    CHECK(turnerWent && onArrow && !onMain, "it turned on its arrow");
    CHECK(otherRed, "the other way had red then");
  }
  forgetDevice();
  if (failures) {
    std::printf("game_signal_turns_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_signal_turns_test: ok");
  return 0;
}
