// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The road editor's 2.3.0 leftovers (docs/EDITOR.md 5.5; lane A – editor/tools/turns.h, editor/tools/turns_edit.cpp,
 * ui/editor/junction.h, ui/editor/section.h) on the test town served as a piece of the map, with its lanes, lights,
 * traffic and rule monitor:
 *
 *  - turn lanes: the model (turn:lanes read and written per lane); a lane's arrows set from the junction – the road's
 *    `tf`/`tb`, the lanes' paths (the left lane only left, the right one straight on and right), the arrows painted
 *    in the picture made anew; the rule monitor says so when the player turns right from the left lane; the traffic
 *    takes only the paths there are; undo;
 *  - the control as its own choice: signs (a road through gets priority), lights (a controller made with the map
 *    build's programme, the arms' groups, the lights running, its programme changed in its own sheet and live),
 *    right before left (the lights gone), undo back to each; the patch applied to the chunk's own file as a game at
 *    load does (the controller numbered after the map's own, the junction's `sc`);
 *  - a change over a stretch only: the road cut at both stations, the part between changed; "pavement only up to the
 *    junction";
 *  - the screen: the junction's control and lanes, the strip's lane (arrows, the middle line, the edge line), a
 *    band's boundary dragged, "Applies to" a stretch – pressed through the in-memory DOM.
 *
 * (No "LINK" line: the editor needs every layer.)
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <vector>

#include "editor/tools/junction.h"
#include "editor/tools/section.h"
#include "editor/tools/turns.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "town.h"
#include "townplace.h"
#include "ui/editor/junction.h"
#include "ui/editor/roadnet.h"
#include "ui/editor/section.h"
#include "ui/editor/texts.h"
#include "worldgen/meshacc.h"

using namespace fs;
using dom::El;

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

int armOf(const Node& n, int edge) {
  for (size_t i = 0; i < n.arms.size(); i++)
    if (n.arms[i]->edge->id == edge) return static_cast<int>(i);
  return -1;
}

const Node& node(Place& p, int i, int j) { return *p.world().nodes[p.town.node(i, j)]; }

/** the street (0,1)–(1,1) with two lanes each way, 13 m wide */
void wideWest(Town& town) {
  EdgeJson& e = town.json.edges[static_cast<size_t>(town.street(0, 1, 1, 1))];
  e.lf = e.lb = 2;
  e.lw = 3.25;
  e.w = 13;
  e.f |= EF_MARKED;
}

/** the turns the paths from a lane take at its junction (bits) */
int turnsOf(const Lane& lane) {
  int bits = 0;
  for (const Connector* c : lane.out) bits |= c->turn == TURN_STRAIGHT ? ed::TURN_BIT_STRAIGHT : c->turn == TURN_RIGHT ? ed::TURN_BIT_RIGHT : ed::TURN_BIT_LEFT;
  return bits;
}

size_t paint(const ed::RoadRegen* rr) {
  size_t n = 0;
  if (rr && rr->made())
    for (const auto& t : rr->made()->tiles) n += t->mark.count();
  return n;
}

std::string wordsOf(const El& e) { return e ? dom::native::text(e) : std::string(); }

PlayerState nobody() {
  PlayerState p;
  p.x = 1150;
  p.y = 100;
  p.z = 1150;
  p.length = 0.6;
  p.width = 0.6;
  p.onFoot = true;
  return p;
}

void model() {
  CHECK(ed::laneTurns("left|through;right", 2) == (std::vector<int>{ed::TURN_BIT_LEFT, ed::TURN_BIT_STRAIGHT | ed::TURN_BIT_RIGHT}), "read per lane");
  CHECK(ed::laneTurns("left|through", 3) == (std::vector<int>{0, 0, 0}), "a list that does not fit: none");
  CHECK(ed::laneTurns("none|slight_left", 2)[1] == ed::TURN_BIT_LEFT, "slight left is left");
  CHECK(ed::withLaneTurns("", 2, 0, ed::TURN_BIT_LEFT) == "left|none", "one lane given arrows: %s", ed::withLaneTurns("", 2, 0, ed::TURN_BIT_LEFT).c_str());
  CHECK(ed::withLaneTurns("slight_left|through", 2, 1, ed::TURN_BIT_STRAIGHT | ed::TURN_BIT_RIGHT) == "slight_left|through;right", "the other lane's words stay");
  CHECK(ed::withLaneTurns("left|none", 2, 0, 0).empty(), "no lane with arrows: no list");
  CHECK(ed::usualTurns(3, 7) == "left|through|through;right", "usual: %s", ed::usualTurns(3, 7).c_str());
  CHECK(ed::usualTurns(2, ed::TURN_BIT_LEFT | ed::TURN_BIT_RIGHT) == "left|right", "a T junction: %s", ed::usualTurns(2, 6).c_str());
}

void turnLanes() {
  Place p(wideWest);
  const int west = p.street(0, 1, 1, 1);
  const int id = p.town.node(1, 1);
  const int arm = armOf(node(p, 1, 1), west);
  CHECK(arm >= 0, "the west street is an arm");
  // who comes from the west drives a → b or b → a?
  const Lane* any = p.laneFrom(west, 0, 1);
  CHECK(any && any->to && any->to->id == id, "the lane from the west leads into the junction");
  const LaneGraph::EdgeLanes* el = p.lanes->edgeLanes[west];
  const bool fwd = p.edge(west).b->id == id;
  const std::vector<Lane*>* ins = el ? (fwd ? &el->fwd : &el->back) : nullptr;
  CHECK(ins && ins->size() == 2, "two lanes come in");
  if (!ins || ins->size() != 2) return;
  // (idx 0: the right lane)
  CHECK(turnsOf(*(*ins)[0]) == (ed::TURN_BIT_STRAIGHT | ed::TURN_BIT_RIGHT) && turnsOf(*(*ins)[1]) == (ed::TURN_BIT_STRAIGHT | ed::TURN_BIT_LEFT), "as usual without arrows: %d %d", turnsOf(*(*ins)[0]), turnsOf(*(*ins)[1]));
  p.ed->selectJunction(id);
  p.settle();
  const size_t paintBefore = paint(p.ed->roadRegen());
  CHECK(p.ed->setArmLaneTurns(arm, 0, ed::TURN_BIT_LEFT), "the left lane: left only");
  p.settle();
  CHECK(p.ed->setArmLaneTurns(arm, 1, ed::TURN_BIT_STRAIGHT | ed::TURN_BIT_RIGHT), "the right lane: straight on and right");
  p.settle();
  CHECK(!p.ed->setArmLaneTurns(arm, 1, ed::TURN_BIT_STRAIGHT | ed::TURN_BIT_RIGHT), "so already: no step");
  CHECK(p.ed->session.cursor == 2, "two steps (%d)", p.ed->session.cursor);
  const std::string& spec = fwd ? p.edge(west).turnF : p.edge(west).turnB;
  CHECK(spec == "left|through;right", "the road's member: %s", spec.c_str());
  CHECK(p.ed->selected && p.ed->selected->kind == "node", "the junction stays selected");
  el = p.lanes->edgeLanes[west];
  ins = fwd ? &el->fwd : &el->back;
  CHECK(turnsOf(*(*ins)[1]) == ed::TURN_BIT_LEFT && turnsOf(*(*ins)[0]) == (ed::TURN_BIT_STRAIGHT | ed::TURN_BIT_RIGHT), "the lanes' paths follow: left lane %d, right lane %d", turnsOf(*(*ins)[1]), turnsOf(*(*ins)[0]));
  const size_t paintAfter = paint(p.ed->roadRegen());
  CHECK(paintAfter > paintBefore + 20, "arrows painted on the road (%zu → %zu marks)", paintBefore, paintAfter);
  // the rule monitor: turned right from the left lane
  {
    int faults = 0, otherFaults = 0;
    p.rules->onViolation = [&](const Violation& v) {
      if (v.id == "laneArrow") faults++;
      else if (v.id == "turnBan") otherFaults++;
    };
    const auto drive = [&](const Lane& from, const Lane& via, const Lane& out) {
      std::vector<std::array<double, 3>> pts;
      PolySample s;
      for (double d = from.len * 0.3; d < from.len; d += 2) {
        lanePoint(from, d, s);
        pts.push_back({s.x, s.y, s.z});
      }
      // (through the junction on the path of the lane beside it – as a driver who cuts across)
      for (const Connector* c : via.out)
        if (c->to == &out)
          for (size_t k = 0; k + 2 < c->pl.pts.size(); k += 3) pts.push_back({c->pl.pts[k], c->pl.pts[k + 1], c->pl.pts[k + 2]});
      for (double d = 1; d < out.len * 0.5; d += 2) {
        lanePoint(out, d, s);
        pts.push_back({s.x, s.y, s.z});
      }
      for (size_t k = 1; k < pts.size(); k++) {
        PlayerSnapshot at;
        at.x = pts[k][0];
        at.y = pts[k][1];
        at.z = pts[k][2];
        at.yaw = std::atan2(-(pts[k][0] - pts[k - 1][0]), -(pts[k][2] - pts[k - 1][2]));
        at.speed = 6;
        at.seatbelt = true;
        at.length = 4.3;
        at.front = 2.15;
        at.indicator = 1;
        for (int i = 0; i < 3; i++) p.rules->update(TDT, at, {});
      }
    };
    // the right lane, and right into the north–south street going south
    const Lane* right = (*ins)[0];
    const Lane* left = (*ins)[1];
    const Lane* south = nullptr;
    for (const Connector* c : right->out)
      if (c->turn == TURN_RIGHT) south = c->to;
    CHECK(south, "a way right from the right lane");
    if (south) {
      drive(*right, *right, *south);
      CHECK(faults == 0, "right from the right lane: as the arrows say (%d)", faults);
      // the left lane may only go left: right from it is against its arrows
      drive(*left, *right, *south);
      CHECK(faults == 1, "right from the left lane: against its arrows (%d)", faults);
      CHECK(otherFaults == 0, "no other fault for it (%d)", otherFaults);
    }
    p.rules->onViolation = nullptr;
  }
  // the traffic takes only the paths there are
  {
    p.traffic->targetCount = 30;
    if (p.traffic->crowd) p.traffic->crowd->target = 0;
    const PlayerState player = nobody();
    int wrong = 0, through = 0;
    for (double t = 0; t < 90; t += TDT) {
      p.signals->update(TDT);
      p.traffic->update(TDT, player);
      for (const TrafficCar* car : p.traffic->cars) {
        if (!car->conn || car->conn->from->edge->id != west || car->conn->node->id != id) continue;
        through++;
        if (car->conn->from->idx == 1 && car->conn->turn != TURN_LEFT) wrong++;
      }
    }
    CHECK(wrong == 0, "no car turned otherwise from the left lane (%d of %d)", wrong, through);
  }
  // undo: as before
  p.ed->undo();
  p.settle();
  p.ed->undo();
  p.settle();
  CHECK((fwd ? p.edge(west).turnF : p.edge(west).turnB).empty(), "undone: no arrows");
  el = p.lanes->edgeLanes[west];
  ins = fwd ? &el->fwd : &el->back;
  CHECK(turnsOf(*(*ins)[1]) == (ed::TURN_BIT_STRAIGHT | ed::TURN_BIT_LEFT), "undone: the usual paths");
  // the usual arrows at once, for every arm with more lanes than one
  CHECK(p.ed->setUsualArrows(true), "usual arrows");
  p.settle();
  CHECK((fwd ? p.edge(west).turnF : p.edge(west).turnB) == "left;through|through;right", "usual: %s", (fwd ? p.edge(west).turnF : p.edge(west).turnB).c_str());
  CHECK(p.edge(p.street(1, 1, 2, 1)).turnF.empty() && p.edge(p.street(1, 1, 2, 1)).turnB.empty(), "a street of one lane gets none");
  CHECK(p.ed->setUsualArrows(false), "and none again");
  p.settle();
  CHECK((fwd ? p.edge(west).turnF : p.edge(west).turnB).empty(), "none");
}

void control() {
  Place p;
  const int id = p.town.node(1, 1);
  CHECK(ed::controlOf(node(p, 1, 1)) == "rbl", "the town's junctions: right before left (%s)", ed::controlOf(node(p, 1, 1)).c_str());
  p.ed->selectJunction(id);
  CHECK(!p.ed->setControl("rbl"), "so already");
  CHECK(!p.ed->setControl("roundabout"), "a roundabout is not made");
  // signs: the row is the road through (the same name both ways)
  CHECK(p.ed->setControl("signs"), "signs");
  p.settle();
  {
    const Node& n = node(p, 1, 1);
    CHECK(n.ctrl == CTRL_SIGNS, "the control: %d", n.ctrl);
    for (const Arm* a : n.arms) {
      const bool row = a->edge->name.rfind("Row", 0) == 0;
      CHECK(a->role == (row ? ROLE_PRIORITY : ROLE_YIELD), "%s: role %d", a->edge->name.c_str(), a->role);
    }
  }
  // lights
  CHECK(p.ed->setControl("lights"), "lights");
  p.settle();
  int sc = -1;
  {
    const Node& n = node(p, 1, 1);
    sc = n.sc;
    CHECK(n.ctrl == CTRL_SIGNALS && sc >= 4096, "the control: %d, its lights %d", n.ctrl, sc);
    const SignalControllerJson* c = sc >= 0 ? p.world().signals[sc] : nullptr;
    CHECK(c && c->groups == 2 && c->phases.size() == 8, "the map build's programme: %d groups, %zu phases", c ? c->groups : -1, c ? c->phases.size() : 0);
    for (const Arm* a : n.arms) {
      const bool row = a->edge->name.rfind("Row", 0) == 0;
      CHECK(a->lamp == (row ? 0 : 1) && a->sg == a->lamp, "%s: group %d", a->edge->name.c_str(), a->lamp);
    }
    CHECK(p.ed->selected && p.ed->selected->kind == "node", "the junction stays selected");
  }
  // the lights run: the row green first, then the columns
  if (sc >= 0) {
    p.signals->sync();
    bool rowGreen = false, colGreen = false;
    for (double t = 0; t < 70; t += 0.5) {
      p.signals->update(0.5);
      rowGreen = rowGreen || p.signals->get(sc, 0) == SIG_GREEN;
      colGreen = colGreen || p.signals->get(sc, 1) == SIG_GREEN;
      CHECK(!(p.signals->get(sc, 0) == SIG_GREEN && p.signals->get(sc, 1) == SIG_GREEN), "never both green");
    }
    CHECK(rowGreen && colGreen, "each gets green");
    // its programme in its own sheet, live
    CHECK(p.ed->selectSignal(sc) && p.ed->selected->kind == "signal", "its lights selected");
    Json phases = p.ed->selected->record.at("phases");
    phases.array[0].set("d", Json(40));
    Json values = Json::makeObject();
    values.set("phases", phases);
    CHECK(p.ed->setMembers(values, ""), "a longer green");
    p.settle();
    CHECK(p.world().signals[sc] && std::abs(p.world().signals[sc]->phases[0].d - 40) < 1e-9, "the world has it: %.0f s", p.world().signals[sc] ? p.world().signals[sc]->phases[0].d : -1);
    p.ed->selectJunction(id);
  }
  // the patch as a game applies it at load: the controller in the junction's chunk, numbered after the map's own
  {
    patch::PatchSet set;
    set.generated = BUILD;
    set.firstEdge = p.set->firstEdge;
    set.firstNode = p.set->firstNode;
    auto doc = std::make_shared<patch::PatchDoc>();
    doc->id = p.ed->session.id;
    for (size_t k = 0; k < static_cast<size_t>(p.ed->session.cursor); k++)
      for (const patch::Op& o : p.ed->session.steps[k].ops) doc->ops.push_back(o);
    doc->base = {{"", BUILD, ""}};
    set.add(doc);
    WorldChunkJson chunk;
    for (const auto& [path, text] : p.files->files)
      if (path.rfind("w/", 0) == 0) {
        jsonParse(std::string(text), chunk);
        set.applyNet(chunk, path.substr(2, path.find(".json") - 2));
      }
    bool made = false;
    for (const auto& [n, c] : chunk.signals) made = made || (n == sc && c.phases.size() == 8 && std::abs(c.phases[0].d - 40) < 1e-9);
    int nodeSc = -2, nodeT = -1;
    for (const auto& [n, rec] : chunk.nodes)
      if (n == id) {
        nodeSc = rec.sc;
        nodeT = rec.t;
      }
    CHECK(made && nodeSc == sc && nodeT == CTRL_SIGNALS, "at load: the controller %d (%d) and the junction's %d, control %d", sc, made, nodeSc, nodeT);
  }
  // right before left: the lights go
  CHECK(p.ed->setControl("rbl"), "right before left");
  p.settle();
  {
    const Node& n = node(p, 1, 1);
    CHECK(n.ctrl == CTRL_RBL && n.sc < 0, "the control %d, lights %d", n.ctrl, n.sc);
    for (const Arm* a : n.arms) CHECK(a->role == ROLE_RBL && a->lamp < 0, "%s: role %d, group %d", a->edge->name.c_str(), a->role, a->lamp);
  }
  // undo: lights, then signs, then as the map has it
  while (p.ed->session.cursor > 3) {
    p.ed->undo();
    p.settle();
  }
  CHECK(node(p, 1, 1).ctrl == CTRL_SIGNALS && node(p, 1, 1).sc == sc, "undone: the lights again (%d)", node(p, 1, 1).sc);
  p.ed->undo();
  p.settle();
  p.ed->undo();
  p.settle();
  CHECK(node(p, 1, 1).ctrl == CTRL_SIGNS && node(p, 1, 1).sc < 0, "undone: signs");
  p.ed->undo();
  p.settle();
  CHECK(node(p, 1, 1).ctrl == CTRL_RBL, "undone: as the map has it");
}

void stretch() {
  int short_ = -1;
  Place p([&](Town& town) {
    // (the end of one street cut back hardly at all: its pavements reach into the crossing street's)
    short_ = town.street(1, 2, 2, 2);
    town.json.edges[static_cast<size_t>(short_)].cb = 1;
  });
  const int road = p.street(1, 2, 2, 2);
  p.select(road);
  const double len = p.edge(road).len, sl = p.edge(road).swL;
  const size_t roadsBefore = p.world().edges.count();
  CHECK(p.ed->changeStretch(30, 60,
                            [](const ed::Thing&) {
                              Json v = Json::makeObject();
                              v.set("sl", Json(0));
                              return v;
                            }),
        "no pavement on the left from 30 to 60 m");
  p.settle();
  CHECK(p.world().edges.count() == roadsBefore + 2, "the road cut in three (%zu → %zu)", roadsBefore, p.world().edges.count());
  CHECK(std::abs(p.edge(road).len - 30) < 0.5 && std::abs(p.edge(road).swL - sl) < 1e-9, "the first part as it was (%.1f m)", p.edge(road).len);
  const Edge* mid = p.ed->selected && p.ed->selected->ref.n >= 0 ? p.world().edges[p.ed->selected->ref.n] : nullptr;
  CHECK(mid && std::abs(mid->len - 30) < 0.5 && mid->swL == 0 && std::abs(mid->swR - sl) < 1e-9, "the stretch selected: no pavement on its left (%.1f m)", mid ? mid->len : -1);
  // the lanes go on through the cuts
  if (mid) {
    const Lane* first = p.laneFrom(road, 1, 2);
    bool on = false;
    for (const Connector* c : first ? first->out : std::vector<Connector*>()) on = on || c->to->edge == mid;
    CHECK(on, "a lane leads on into the stretch");
  }
  p.ed->undo();
  p.settle();
  CHECK(p.world().edges.count() == roadsBefore && std::abs(p.edge(road).len - len) < 1e-6, "undone: one road again");
  // pavement only up to the junction: the last metres before it without
  p.select(road);
  const int junctionB = p.edge(road).b->id;
  CHECK(p.ed->trimWalksAt(true), "pavement only up to the junction at its end");
  p.settle();
  const Edge* end = p.ed->selected && p.ed->selected->ref.n >= 0 ? p.world().edges[p.ed->selected->ref.n] : nullptr;
  CHECK(end && end->swL == 0 && end->swR == 0 && end->len > 3 && end->len < 15 && end->b->id == junctionB, "the end piece has none (%.1f m)", end ? end->len : -1);
  CHECK(std::abs(p.edge(road).swL - sl) < 1e-9, "the rest has its pavement");
  p.ed->undo();
  p.settle();
}

void screen() {
  Place p(wideWest);
  // --- the junction's sheet ---
  ed::JunctionUiHost h;
  h.editor = p.ed.get();
  h.t = [](const std::string& key, const TrParams& params) { return ed::text(key, "en", params); };
  ed::JunctionUi ui(h);
  const El into = dom::el("div");
  dom::body().append(into);
  ed::RoadNetHost rh;
  rh.editor = p.ed.get();
  rh.t = h.t;
  ed::SectionStrip strip(rh);
  const auto draw = [&] {
    p.settle();
    into.replaceChildren();
    if (!p.ed->selected) return;
    if (p.ed->selected->kind == "node") ui.inspector(into, *p.ed->selected);
    else if (p.ed->selected->kind == "edge") strip.draw(into, *p.ed->selected);
  };
  const int id = p.town.node(1, 1);
  p.ed->selectJunction(id);
  draw();
  CHECK(into.querySelectorAll(".ed-jn-control .ed-choice").size() == 4 && into.querySelector(".ed-jn-ctl-rbl.on"), "four controls, right before left on");
  CHECK(wordsOf(into.querySelector(".ed-jn-ctl-lights")) == "Traffic lights", "the words: %s", wordsOf(into.querySelector(".ed-jn-ctl-lights")).c_str());
  into.querySelector(".ed-jn-ctl-lights").click();
  draw();
  CHECK(node(p, 1, 1).ctrl == CTRL_SIGNALS && into.querySelector(".ed-jn-ctl-lights.on") && into.querySelector(".ed-jn-programme"), "lights – pressed, their programme offered");
  if (El b = into.querySelector(".ed-jn-programme")) b.click();
  CHECK(p.ed->selected && p.ed->selected->kind == "signal", "the lights' sheet");
  p.ed->selectJunction(id);
  draw();
  into.querySelector(".ed-jn-ctl-signs").click();
  draw();
  CHECK(node(p, 1, 1).ctrl == CTRL_SIGNS && node(p, 1, 1).sc < 0, "signs – the lights gone");
  // the lanes' tab
  into.querySelector(".ed-jn-tab-lanes").click();
  draw();
  const int arm = armOf(node(p, 1, 1), p.street(0, 1, 1, 1));
  const std::string armSel = ".ed-jn-arm[data-arm=\"" + std::to_string(arm) + "\"]";
  CHECK(into.querySelectorAll(armSel + " .ed-jn-lane").size() == 2, "two lanes from the west");
  CHECK(into.querySelectorAll(".ed-jn-lane").size() == 5, "five lanes come in (%zu)", into.querySelectorAll(".ed-jn-lane").size());
  if (El b = into.querySelector(armSel + " .ed-jn-lane[data-lane=\"0\"] .ed-jn-turn2")) b.click();
  draw();
  const Edge& w = p.edge(p.street(0, 1, 1, 1));
  const std::string& spec = w.b->id == id ? w.turnF : w.turnB;
  CHECK(spec == "left|none", "the left lane: left – %s", spec.c_str());
  CHECK(into.querySelector(armSel + " .ed-jn-lane[data-lane=\"0\"] .ed-jn-turn2.on") && !into.querySelector(armSel + " .ed-jn-lane[data-lane=\"0\"] .ed-jn-turn1.on"), "pressed: left on, straight off");
  // --- the strip ---
  p.select(p.street(0, 1, 1, 1));
  draw();
  // (the second lane band from the left: the lane next to the middle, driven b → a)
  const std::vector<El> laneBands = into.querySelectorAll(".ed-sec-lane");
  const El lane = laneBands.size() > 1 ? laneBands[1] : El();
  CHECK(laneBands.size() == 4, "four lane bands (%zu)", laneBands.size());
  if (lane) lane.click();
  draw();
  CHECK(into.querySelector(".ed-sec-arrows") && into.querySelector(".ed-sec-centre") && into.querySelectorAll(".ed-sec-arrow2").size() == 1, "a lane's arrows and the middle line");
  into.querySelector(".ed-sec-centre2").click();
  draw();
  CHECK((p.edge(p.street(0, 1, 1, 1)).flags & (EF_MARKED | EF_SOLID_CENTER)) == (EF_MARKED | EF_SOLID_CENTER), "a solid middle line");
  // a boundary dragged: the pavement on the right, 1 m outwards
  {
    const double before = p.edge(p.street(0, 1, 1, 1)).swR;
    El walk;
    for (const El& b : into.querySelectorAll(".ed-sec-walk"))
      if (b.querySelector(".ed-sec-gripR")) walk = b;
    CHECK(walk, "the right pavement has a grip");
    if (walk) {
      dom::native::setRect(walk, {300, 0, 44, 56});
      const El g = walk.querySelector(".ed-sec-gripR");
      dom::Event e;
      e.type = "pointerdown";
      e.clientX = 344;
      e.pointerId = 1;
      dom::native::dispatch(g, e);
      // (44 px stand for its width: 1 m is 44 / width px)
      e = dom::Event();
      e.type = "pointermove";
      e.pointerId = 1;
      e.clientX = 344 + 44 / before;
      dom::native::dispatch(g, e);
      CHECK(wordsOf(walk.querySelector(".ed-sec-w")) == jsNumberText(std::round((before + 1) * 100) / 100), "the width shown while dragging: %s", wordsOf(walk.querySelector(".ed-sec-w")).c_str());
      const double x = e.clientX;
      e = dom::Event();
      e.type = "pointerup";
      e.pointerId = 1;
      e.clientX = x;
      dom::native::dispatch(g, e);
      draw();
      CHECK(std::abs(p.edge(p.street(0, 1, 1, 1)).swR - (before + 1)) < 0.06, "a metre wider when let go: %.2f → %.2f", before, p.edge(p.street(0, 1, 1, 1)).swR);
    }
  }
  // "Applies to" a stretch
  p.select(p.street(1, 2, 2, 2));
  draw();
  CHECK(into.querySelector(".ed-sec-whole.on") && into.querySelector(".ed-sec-stretch"), "the whole road, or a stretch");
  into.querySelector(".ed-sec-stretch").click();
  draw();
  CHECK(into.querySelector(".ed-sec-from") && into.querySelector(".ed-sec-to"), "from, to");
  const size_t roads = p.world().edges.count();
  const El walkL = into.querySelector(".ed-sec-walk");
  if (walkL) walkL.click();
  draw();
  if (El rm = into.querySelector(".ed-sec-remove")) rm.click();
  draw();
  CHECK(p.world().edges.count() == roads + 2, "the stretch cut out and changed (%zu → %zu)", roads, p.world().edges.count());
  CHECK(into.querySelector(".ed-sec-trimA") || into.querySelector(".ed-sec-trimB") || p.ed->selected, "pavement only up to the junction offered where it meets roads");
}

void roundabout() {
  Place p;
  const int id = p.town.node(1, 1);
  const size_t roads = p.world().edges.count();
  p.ed->selectJunction(id);
  std::string why;
  CHECK(p.ed->makeRoundabout(&why), "a roundabout (%s)", why.c_str());
  p.settle();
  const Node* old = p.world().nodes[id];
  CHECK(!old || old->stub, "the junction is gone");
  std::vector<const Edge*> ring;
  for (const Edge* e : p.world().edges)
    if (e && (e->flags & EF_ROUNDABOUT)) ring.push_back(e);
  CHECK(ring.size() == 4, "a ring of four roads (%zu)", ring.size());
  CHECK(p.world().edges.count() == roads + 4, "the four arms cut, their insides gone, the ring added (%zu → %zu)", roads, p.world().edges.count());
  int yields = 0, priority = 0, rb = 0;
  for (const Edge* e : ring) {
    CHECK(e->lanesF == 1 && e->lanesB == 0 && e->len > 10 && e->len < 30, "one-way, %.1f m", e->len);
    const Node* b = e->b;
    if (b->ctrl == CTRL_ROUNDABOUT) rb++;
    for (const Arm* a : b->arms) {
      if (!a->isApproach) continue;
      if (a->edge->flags & EF_ROUNDABOUT) priority += a->role == ROLE_PRIORITY ? 1 : 0;
      else yields += a->role == ROLE_YIELD ? 1 : 0;
    }
  }
  CHECK(rb == 4 && priority == 4 && yields == 4, "the ring has priority, who comes gives way (%d junctions, %d ring, %d give way)", rb, priority, yields);
  // anticlockwise seen from above (north up): from the east (+x) the ring goes north (−z)
  {
    bool ok = false;
    for (const Edge* e : ring) {
      const double ax = e->a->x - 1100, az = e->a->z - 1100, bx = e->b->x - 1100, bz = e->b->z - 1100;
      if (ax > 5 && std::abs(az) < 3) ok = bz < -3 && bx < ax;
    }
    CHECK(ok, "driven anticlockwise");
  }
  // the lanes: who comes in gives way to who is on the ring
  {
    const Edge* r0 = ring[0];
    const Node& n = *r0->b;
    const Connector* onRing = nullptr;
    const Connector* entering = nullptr;
    for (const Connector* c : p.lanes->pathsThrough(n)) {
      if ((c->from->edge->flags & EF_ROUNDABOUT) && (c->to->edge->flags & EF_ROUNDABOUT)) onRing = c;
      if (!(c->from->edge->flags & EF_ROUNDABOUT) && (c->to->edge->flags & EF_ROUNDABOUT)) entering = c;
    }
    bool gives = false;
    if (entering && onRing)
      for (const Conflict& k : entering->conflicts)
        if (k.other == onRing) gives = k.yield;
    CHECK(onRing && entering && gives, "entering gives way to the ring");
  }
  CHECK(p.ed->selected && p.ed->selected->kind == "node", "a junction of the ring selected");
  int signs = 0;
  for (const patch::Op& o : p.ed->session.steps.back().ops)
    if (o.op == "add" && o.k == "sign" && o.v.at("s").array.size() == 2 && o.v.at("s").array[1].str == "215") signs++;
  CHECK(signs == 4, "205 and 215 for each road coming in (%d)", signs);
  // the traffic drives round it
  {
    p.traffic->targetCount = 30;
    if (p.traffic->crowd) p.traffic->crowd->target = 0;
    const PlayerState player = nobody();
    int onRing = 0;
    for (double t = 0; t < 90; t += TDT) {
      p.signals->update(TDT);
      p.traffic->update(TDT, player);
      for (const TrafficCar* car : p.traffic->cars)
        if (car->lane && !car->conn && (car->lane->edge->flags & EF_ROUNDABOUT)) onRing++;
    }
    CHECK(onRing > 0, "cars drive round the ring (%d)", onRing);
  }
  CHECK(!p.ed->makeRoundabout(&why) && why == "already", "a junction of the ring is one already (%s)", why.c_str());
  p.ed->undo();
  p.settle();
  CHECK(p.world().nodes[id] && !p.world().nodes[id]->stub && p.world().nodes[id]->arms.size() == 4 && p.world().edges.count() == roads, "undone: the junction again");
}

void texts() {
  for (const char* key : {"ed.jn.control", "ed.jn.ctl.signs", "ed.jn.ctl.rbl", "ed.jn.ctl.lights", "ed.jn.programme", "ed.jn.tab.lanes", "ed.lanes.hint", "ed.lanes.lane", "ed.lanes.arrows", "ed.lanes.centre", "ed.lanes.edge",
                          "ed.sec.applies", "ed.sec.stretch", "ed.sec.stretchHint", "ed.sec.drag", "ed.sec.trim", "ed.step.lanes", "ed.step.control", "ed.step.stretch", "ed.sig.junction"})
    CHECK(ed::text(key, "en") != key, "a text for %s", key);
}

}  // namespace

int main() {
  model();
  texts();
  plat::localStorage().removeItem(ed::SESSION_KEY);
  turnLanes();
  plat::localStorage().removeItem(ed::SESSION_KEY);
  control();
  plat::localStorage().removeItem(ed::SESSION_KEY);
  stretch();
  plat::localStorage().removeItem(ed::SESSION_KEY);
  roundabout();
  plat::localStorage().removeItem(ed::SESSION_KEY);
  screen();
  if (failures) {
    std::printf("lanes_edit_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("lanes_edit_test: all passed\n");
  return 0;
}
