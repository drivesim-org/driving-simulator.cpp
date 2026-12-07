// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The junction view and the strip along a road (slice R3 of docs/EDITOR.md 5.5 (c), (d); editor/tools/junction.h,
 * editor/tools/junction_edit.cpp, ui/editor/junction.h) on the test town served as a piece of the map, with its
 * lanes, traffic and people:
 *
 *  - a junction is selected by its number, found again by its ref;
 *  - who gives way on its arms: the world's arms, its control and the lanes' conflicts (who yields to whom) follow,
 *    undo brings right before left back;
 *  - a turn forbidden: the world knows, no path leads that way any more; allowed again;
 *  - a corner rounder: its radius and where its roads end; the junction moved: its roads' ends with it;
 *  - a zebra crossing over an arm and along a road: the world's crossings, the picture made anew – a person waits at
 *    it and the car coming stops until they are over; calming and a build-out along a road;
 *  - the screen: the sheet's tabs and buttons pressed through the in-memory DOM.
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
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "sim/pedestrians.h"
#include "world/roadfeatures.h"
#include "town.h"
#include "townplace.h"
#include "ui/editor/junction.h"
#include "ui/editor/texts.h"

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

/** the arm of junction `n` whose road is `edge` (-1: none) */
int armOf(const Node& n, int edge) {
  for (size_t i = 0; i < n.arms.size(); i++)
    if (n.arms[i]->edge->id == edge) return static_cast<int>(i);
  return -1;
}

/** the path straight on through junction (i, j) for who comes on the street from grid point (fi, fj) */
const Connector* straightFrom(Place& p, int fi, int fj, int i, int j) {
  Lane* lane = p.laneFrom(p.street(fi, fj, i, j), fi, fj);
  if (!lane) return nullptr;
  for (const Connector* c : lane->out)
    if (c->node && c->node->id == p.town.node(i, j) && c->turn == TURN_STRAIGHT) return c;
  return nullptr;
}

/** does `a` give way to `b` where they cross (none: they do not cross) */
std::optional<bool> yieldsTo(const Connector* a, const Connector* b) {
  if (!a || !b) return std::nullopt;
  for (const Conflict& k : a->conflicts)
    if (k.other == b) return k.yield;
  return std::nullopt;
}

const Node& node(Place& p, int i, int j) { return *p.world().nodes[p.town.node(i, j)]; }

void selects() {
  Place p;
  const int id = p.town.node(1, 1);
  CHECK(p.ed->selectJunction(id), "selected by its number");
  CHECK(p.ed->selected && p.ed->selected->kind == "node" && p.ed->selected->ref.n == id, "a junction");
  CHECK(p.ed->selected && p.ed->selected->record.at("arms").array.size() == 4, "its four arms in the record");
  CHECK(p.ed->selected && !p.ed->selected->label.empty(), "named by its roads: %s", p.ed->selected ? p.ed->selected->label.c_str() : "");
  if (!p.ed->selected) return;
  const std::optional<ed::Thing> found = ed::findThing(p.ed->selected->ref, p.ed->world());
  CHECK(found && found->kind == "node" && found->ref.n == id, "found again by its ref");
}

void roles() {
  Place p;
  const int id = p.town.node(1, 1);
  const Node& n0 = node(p, 1, 1);
  CHECK(n0.ctrl == CTRL_RBL, "right before left at first");
  const Connector* row = straightFrom(p, 0, 1, 1, 1);
  const Connector* col = straightFrom(p, 1, 0, 1, 1);
  CHECK(row && col && yieldsTo(row, col).has_value(), "the two paths straight on cross");
  const int west = armOf(n0, p.street(0, 1, 1, 1)), east = armOf(n0, p.street(1, 1, 2, 1));
  const int north = armOf(n0, p.street(1, 0, 1, 1)), south = armOf(n0, p.street(1, 1, 1, 2));
  p.ed->selectJunction(id);
  CHECK(p.ed->setArmRole(west, ROLE_PRIORITY), "west: priority");
  p.settle();
  CHECK(p.ed->selected && p.ed->selected->kind == "node", "the junction stays selected");
  CHECK(p.ed->setArmRole(east, ROLE_PRIORITY), "east: priority");
  p.settle();
  CHECK(p.ed->setArmRole(north, ROLE_YIELD), "north: give way");
  p.settle();
  CHECK(p.ed->setArmRole(south, ROLE_STOP), "south: stop");
  p.settle();
  CHECK(!p.ed->setArmRole(south, ROLE_STOP), "the same again: nothing");
  const Node& n = node(p, 1, 1);
  CHECK(n.arms[static_cast<size_t>(west)]->role == ROLE_PRIORITY && n.arms[static_cast<size_t>(east)]->role == ROLE_PRIORITY && n.arms[static_cast<size_t>(north)]->role == ROLE_YIELD &&
            n.arms[static_cast<size_t>(south)]->role == ROLE_STOP,
        "the world's arms have the roles");
  CHECK(n.ctrl == CTRL_SIGNS, "ruled by signs now (%d)", n.ctrl);
  // the traffic obeys: who comes from the north gives way to who comes along the row – not the other way round
  row = straightFrom(p, 0, 1, 1, 1);
  col = straightFrom(p, 1, 0, 1, 1);
  CHECK(yieldsTo(col, row) == std::optional<bool>(true) && yieldsTo(row, col) == std::optional<bool>(false), "the column gives way to the row");
  const patch::Loaded* l = p.set->byId(p.ed->session.id);
  CHECK(l && l->doc->ops.size() == 4 && l->doc->ops[0].t.k == "node" && l->doc->ops[0].v.has("arms") && l->doc->ops[0].v.has("t"), "the patch sets the junction's arms (and its control)");
  // the other way round
  p.ed->selectJunction(id);
  p.ed->setArmRole(north, ROLE_PRIORITY);
  p.settle();
  p.ed->setArmRole(south, ROLE_PRIORITY);
  p.settle();
  p.ed->setArmRole(west, ROLE_YIELD);
  p.settle();
  p.ed->setArmRole(east, ROLE_YIELD);
  p.settle();
  row = straightFrom(p, 0, 1, 1, 1);
  col = straightFrom(p, 1, 0, 1, 1);
  CHECK(yieldsTo(row, col) == std::optional<bool>(true) && yieldsTo(col, row) == std::optional<bool>(false), "now the row gives way to the column");
  while (p.ed->undo()) p.settle();
  CHECK(node(p, 1, 1).ctrl == CTRL_RBL && node(p, 1, 1).arms[static_cast<size_t>(west)]->role == ROLE_RBL, "undone: right before left again");
  p.ed->selectJunction(id);
  p.ed->setArmRole(west, ROLE_PRIORITY);
  p.settle();
  CHECK(node(p, 1, 1).ctrl == CTRL_SIGNS, "one sign: signs");
  p.ed->setArmRole(west, ROLE_RBL);
  p.settle();
  CHECK(node(p, 1, 1).ctrl == CTRL_RBL, "all equal again: right before left");
}

void turns() {
  Place p;
  const int id = p.town.node(1, 1);
  const Node& n0 = node(p, 1, 1);
  const int west = armOf(n0, p.street(0, 1, 1, 1)), north = armOf(n0, p.street(1, 0, 1, 1));
  const auto leadsInto = [&](int edge) {
    Lane* lane = p.laneFrom(p.street(0, 1, 1, 1), 0, 1);
    if (!lane) return false;
    for (const Connector* c : lane->out)
      if (c->to && c->to->edge && c->to->edge->id == edge) return true;
    return false;
  };
  const int northSt = p.street(1, 0, 1, 1), westSt = p.street(0, 1, 1, 1);
  CHECK(leadsInto(northSt), "from the west into the north street: a path");
  p.ed->selectJunction(id);
  CHECK(!ed::turnBanned(p.world(), n0, west, north), "allowed at first");
  CHECK(p.ed->setTurnAllowed(west, north, false), "forbidden");
  p.settle();
  CHECK(ed::turnBanned(p.world(), node(p, 1, 1), west, north) && p.world().isBanned(westSt, id, northSt), "the world knows");
  CHECK(!leadsInto(northSt) && leadsInto(p.street(1, 1, 2, 1)), "no path leads that way – straight on still does");
  CHECK(p.ed->selected && p.ed->selected->kind == "node", "the junction stays selected");
  CHECK(p.ed->setTurnAllowed(west, north, true), "allowed again");
  p.settle();
  CHECK(!p.world().isBanned(westSt, id, northSt) && leadsInto(northSt), "the path is back");
  p.ed->undo();
  p.settle();
  CHECK(p.world().isBanned(westSt, id, northSt), "undone: forbidden");
  p.ed->undo();
  p.settle();
  CHECK(!p.world().isBanned(westSt, id, northSt), "undone: allowed");
}

void cornersAndMove() {
  Place p;
  const int id = p.town.node(1, 1);
  p.ed->selectJunction(id);
  const double r0 = node(p, 1, 1).fr.empty() ? 0 : node(p, 1, 1).fr[0];
  const double cut0 = node(p, 1, 1).arms[0]->cut;
  CHECK(p.ed->setCornerRadius(0, r0 + 4), "corner 0 rounder (%.2f → %.2f)", r0, r0 + 4);
  p.settle();
  const Node& n = node(p, 1, 1);
  CHECK(!n.fr.empty() && std::abs(n.fr[0] - (r0 + 4)) < 0.05, "its radius (%.2f)", n.fr.empty() ? -1 : n.fr[0]);
  CHECK(n.arms[0]->cut > cut0 + 0.5, "its road ends further out (%.2f → %.2f)", cut0, n.arms[0]->cut);
  CHECK(n.shape && n.shape->corners.size() == 4 && std::abs(n.shape->corners[0].r - (r0 + 4)) < 0.05, "the junction's shape has it");
  ed::RoadRegen* rr = p.ed->roadRegen();
  CHECK(rr && rr->junctions() >= 1, "the junction is made anew in the picture");
  p.ed->undo();
  p.settle();
  CHECK(std::abs(node(p, 1, 1).fr[0] - r0) < 0.05 && std::abs(node(p, 1, 1).arms[0]->cut - cut0) < 0.05, "undone");
  // moved: its roads end where it is now
  p.ed->selectJunction(id);
  const double x0 = node(p, 1, 1).x, z0 = node(p, 1, 1).z;
  CHECK(p.ed->moveJunction(x0 + 6, z0 - 4), "moved");
  p.settle();
  const Node& m = node(p, 1, 1);
  CHECK(std::abs(m.x - (x0 + 6)) < 0.01 && std::abs(m.z - (z0 - 4)) < 0.01, "the world's junction is there (%.2f %.2f)", m.x, m.z);
  bool ends = true;
  for (const Arm* a : m.arms) {
    const std::vector<double>& pts = a->edge->pl.pts;
    const size_t k = a->out ? 0 : pts.size() - 3;
    ends = ends && std::abs(pts[k] - m.x) < 0.01 && std::abs(pts[k + 2] - m.z) < 0.01;
  }
  CHECK(ends, "its roads end there");
  CHECK(p.ed->selected && p.ed->selected->kind == "node" && std::abs(p.ed->selected->x - m.x) < 0.01, "selected where it is now");
  CHECK(p.ed->moveTo(m.x + 1, m.z), "moveTo moves a junction (the shell's drag)");
  p.settle();
  CHECK(std::abs(node(p, 1, 1).x - (x0 + 7)) < 0.01, "one more metre");
  while (p.ed->undo()) p.settle();
  CHECK(std::abs(node(p, 1, 1).x - x0) < 0.01 && std::abs(node(p, 1, 1).z - z0) < 0.01, "undone: where it was");
}

void zebras() {
  Place p;
  Traffic& traffic = *p.traffic;
  traffic.targetCount = 0;
  traffic.crowd->clock = [] { return 12.0; };
  traffic.crowd->target = 0;
  // over an arm of a junction
  const int id = p.town.node(1, 1);
  const int street = p.street(1, 1, 2, 1);
  p.ed->selectJunction(id);
  const int east = armOf(node(p, 1, 1), street);
  CHECK(p.ed->setArmCrossing(east, XING_ZEBRA), "a zebra over the east arm");
  p.settle();
  const Edge* e = p.world().edges[street];
  CHECK(e && e->xings.size() == 1 && e->xings[0].k == XING_ZEBRA, "the road has it");
  CHECK(e && ed::armCrossing(*node(p, 1, 1).arms[static_cast<size_t>(east)]) == 0, "at the junction");
  bool listed = false;
  for (const CrossingJson* c : p.world().crossings) listed = listed || (e && !e->xings.empty() && c == &e->xings[0]);
  CHECK(listed, "among the world's crossings");
  CHECK(p.ed->setArmCrossing(east, XING_UNMARKED), "made one without markings");
  p.settle();
  e = p.world().edges[street];
  CHECK(e && e->xings.size() == 1 && e->xings[0].k == XING_UNMARKED, "unmarked");
  CHECK(p.ed->setArmCrossing(east, -1), "taken away");
  p.settle();
  e = p.world().edges[street];
  CHECK(e && e->xings.empty(), "none");
  while (p.ed->undo()) p.settle();

  // along a road: a zebra in the middle of the street east of (1, 1)
  p.select(street);
  e = p.world().edges[street];
  const double mid = std::round(e->len / 2 * 100) / 100;
  CHECK(p.ed->addRoadFeature("zebra", mid), "a zebra along the road");
  p.settle();
  e = p.world().edges[street];
  CHECK(e && e->xings.size() == 1 && std::abs(e->xings[0].s - mid) < 0.02, "there (%.2f)", e && !e->xings.empty() ? e->xings[0].s : -1);
  CHECK(p.ed->selected && p.ed->selected->kind == "edge" && p.ed->selected->ref.n == street, "the road stays selected");
  ed::RoadRegen* rr = p.ed->roadRegen();
  CHECK(rr && rr->made() && rr->roads() >= 1, "the road is made anew in the picture (its stripes)");
  const std::vector<ed::RoadFeature> feats = ed::roadFeatures(*e);
  CHECK(feats.size() == 1 && feats[0].kind == "zebra" && feats[0].index == 0, "the strip lists it");
  CHECK(p.ed->moveRoadFeature("zebra", 0, mid + 6), "moved along");
  p.settle();
  e = p.world().edges[street];
  CHECK(e && std::abs(e->xings[0].s - (mid + 6)) < 0.02, "6 m on");
  p.ed->undo();
  p.settle();
  e = p.world().edges[street];
  if (!e || e->xings.empty()) return;
  const CrossingJson* zebra = &e->xings[0];
  // somebody wants over it (from the left side of a → b to the right); a car comes along the street
  Edge& road = *p.world().edges[street];
  WalkerOptions o;
  o.look = 7;
  o.age = AGE::ADULT;
  o.bold = false;
  o.pace = 1.3;
  o.idle = 0;
  o.goal = WalkerOptions::Goal{&road, -1, zebra->s + 8, ""};
  Walker* w = traffic.crowd->add(road, 1, zebra->s - 10, 1, o);
  CHECK(w != nullptr, "a person on the pavement");
  if (!w) return;
  PolySample zp;
  samplePolyline(road.pl, zebra->s, zp);
  // (where a car is along the road: its station)
  const auto stationOf = [&](const TrafficCar* c) {
    PolyProjection pr;
    projectOnPolyline(road.pl, c->x, c->z, pr);
    return pr.s;
  };
  const bool fromA = road.a->id == id;
  // (whoever plays stands on foot near by: the traffic keeps its cars round them – one far off is taken away)
  PlayerState player;
  {
    PolySample near;
    samplePolyline(road.pl, zebra->s, near);
    player.x = near.x + near.tz * 40;
    player.z = near.z - near.tx * 40;
    player.y = near.y;
    player.length = 0.6;
    player.width = 0.6;
    player.onFoot = true;
  }
  TrafficCar* car = nullptr;
  bool waited = false, crossed = false, overWhileOn = false, carPassed = false;
  double minV = 99;
  for (double t = 0; t < 90; t += TDT) {
    p.signals->update(TDT);
    traffic.update(TDT, player);
    if (w->crossing == zebra && (w->state == "wait" || w->state == "cross")) waited = true;
    if (w->crossing == zebra && w->state == "cross") crossed = true;
    // the car: once they are at the kerb, 45 m before the zebra on the lane towards it
    if (!car && waited) {
      Lane* lane = p.laneFrom(street, 1, 1);
      if (lane) car = traffic.addCar(*lane, std::max(0.0, (fromA ? zebra->s : road.len - zebra->s) - 45));
    }
    if (car) {
      const double ahead = (stationOf(car) - zebra->s) * (fromA ? 1 : -1);
      if (w->state == "cross" && ahead > -1 && ahead < 2) overWhileOn = true;
      if (w->crossing == zebra && (w->state == "cross" || w->waited > 0.3)) minV = std::min(minV, car->v);
      if (ahead > 5) carPassed = true;
    }
    if (crossed && w->state != "cross" && carPassed) break;
  }
  CHECK(waited, "they came to the new zebra crossing (state %s)", w->state.c_str());
  CHECK(crossed, "and crossed there");
  CHECK(car != nullptr, "a car came");
  CHECK(minV < 0.5, "it stopped for them (slowest %.2f m/s)", minV);
  CHECK(!overWhileOn, "it did not drive over the crossing while they were on it");
  CHECK(carPassed, "and drove on afterwards");
}

void calming() {
  Place p;
  const int street = p.street(1, 2, 2, 2);
  p.select(street);
  const Edge* e = p.world().edges[street];
  const double mid = e->len / 2;
  PolySample at;
  samplePolyline(e->pl, mid, at);
  SurfaceHit hit;
  p.world().surfaceAt(at.x, at.z, at.y + 1, hit);
  const double y0 = hit.y;
  CHECK(p.ed->addRoadFeature("hump", mid), "a hump");
  p.settle();
  e = p.world().edges[street];
  CHECK(e && e->calm && e->calm->size() == CALM_STRIDE && (*e->calm)[1] == CALM_HUMP, "the road has it");
  p.world().surfaceAt(at.x, at.z, at.y + 1, hit);
  CHECK(hit.y > y0 + 0.05, "the wheels feel it (%.3f → %.3f)", y0, hit.y);
  CHECK(p.ed->addRoadFeature("buildout", mid - 25, 1), "a build-out on the left");
  p.settle();
  e = p.world().edges[street];
  CHECK(e && e->narrow && e->narrow->size() == 1 && (*e->narrow)[0].side == 1, "the road is narrower there");
  const std::vector<ed::RoadFeature> feats = ed::roadFeatures(*e);
  CHECK(feats.size() == 2 && feats[0].kind == "buildout" && feats[1].kind == "hump", "the strip, by stations");
  CHECK(p.ed->removeRoadFeature("hump", 0), "the hump taken away");
  p.settle();
  e = p.world().edges[street];
  CHECK(e && (!e->calm || e->calm->empty()), "gone");
  while (p.ed->undo()) p.settle();
  e = p.world().edges[street];
  CHECK(e && !e->calm && (!e->narrow || e->narrow->empty()), "all undone");
}

std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

void screen() {
  Place p;
  bool moving = false;
  ed::JunctionUiHost h;
  h.editor = p.ed.get();
  h.t = [](const std::string& key, const TrParams& params) { return ed::text(key, "en", params); };
  h.moving = [&moving] { return moving; };
  h.setMoving = [&moving](bool on) { moving = on; };
  ed::JunctionUi ui(h);
  const El into = dom::el("div");
  dom::body().append(into);
  const auto draw = [&] {
    p.settle();
    into.replaceChildren();
    if (!p.ed->selected) return;
    if (p.ed->selected->kind == "node") ui.inspector(into, *p.ed->selected);
    else ui.roadExtra(into, *p.ed->selected);
  };
  const int id = p.town.node(1, 1);
  p.ed->selectJunction(id);
  draw();
  CHECK(into.querySelectorAll(".ed-jn-tabs .ed-choice").size() == 5 && into.querySelector(".ed-jn-tab-roles.on"), "five tabs (2.3: lanes), right of way shown");
  CHECK(into.querySelectorAll(".ed-jn-arm").size() == 4 && into.querySelectorAll(".ed-jn-arm .ed-jn-role3.on").size() == 4, "four arms, all right before left");
  CHECK(wordsOf(into.querySelector(".ed-jn-arm .ed-jn-role1")) == "Give way", "the words: %s", wordsOf(into.querySelector(".ed-jn-arm .ed-jn-role1")).c_str());
  into.querySelector(".ed-jn-arm[data-arm=\"0\"] .ed-jn-role1").click();
  draw();
  CHECK(node(p, 1, 1).arms[0]->role == ROLE_YIELD && into.querySelector(".ed-jn-arm[data-arm=\"0\"] .ed-jn-role1.on"), "arm 0 gives way – pressed");
  into.querySelector(".ed-jn-move").click();
  CHECK(moving, "Move switched on");
  // turns
  into.querySelector(".ed-jn-tab-turns").click();
  draw();
  const std::vector<El> exits = into.querySelectorAll(".ed-jn-arm[data-arm=\"0\"] .ed-jn-exit");
  CHECK(exits.size() == 3 && exits[0].matches(".on"), "three ways out of arm 0, allowed (%zu)", exits.size());
  if (!exits.empty()) {
    const int to = std::atoi(exits[0].dataset("to").c_str());
    exits[0].click();
    draw();
    CHECK(ed::turnBanned(p.world(), node(p, 1, 1), 0, to) && into.querySelector(".ed-jn-arm[data-arm=\"0\"] .ed-jn-exit.ed-off"), "forbidden – pressed");
  }
  // corners
  into.querySelector(".ed-jn-tab-corners").click();
  draw();
  const double r0 = node(p, 1, 1).fr[0];
  CHECK(into.querySelectorAll(".ed-jn-corner").size() == 4, "four corners");
  into.querySelector(".ed-jn-corner[data-corner=\"0\"] .ed-more").click();
  draw();
  CHECK(std::abs(node(p, 1, 1).fr[0] - (r0 + 1)) < 0.05, "corner 0 a metre rounder (%.2f → %.2f)", r0, node(p, 1, 1).fr[0]);
  // crossings
  into.querySelector(".ed-jn-tab-crossings").click();
  draw();
  into.querySelector(".ed-jn-arm[data-arm=\"1\"] .ed-jn-xing2").click();
  draw();
  {
    const Arm& arm1 = *node(p, 1, 1).arms[1];
    const int at = ed::armCrossing(arm1);
    CHECK(at >= 0 && arm1.edge->xings[static_cast<size_t>(at)].k == XING_ZEBRA && into.querySelector(".ed-jn-arm[data-arm=\"1\"] .ed-jn-xing2.on"), "a zebra over arm 1 – pressed");
  }
  // a road: its junctions, the strip
  p.select(p.street(1, 2, 2, 2));
  draw();
  CHECK(into.querySelector(".ed-road-junctionA") && into.querySelector(".ed-road-junctionB"), "its junctions to select");
  CHECK(into.querySelector(".ed-along") && wordsOf(into.querySelector(".ed-along h4")) == "Along the road" && into.querySelectorAll(".ed-along-row").size() == 0, "the strip, empty");
  into.querySelector(".ed-along-add-zebra").click();
  draw();
  CHECK(into.querySelectorAll(".ed-along-row").size() == 1 && into.querySelectorAll(".ed-along-mark").size() == 1, "a zebra on it – a row and a mark");
  CHECK(ui.outlines().size() == 1 && ui.outlines()[0].pin, "and a pin on the picture");
  if (El rm = into.querySelector(".ed-along-row .ed-along-remove")) rm.click();
  draw();
  CHECK(into.querySelectorAll(".ed-along-row").size() == 0, "taken away");
  if (El j = into.querySelector(".ed-road-junctionA")) j.click();
  draw();
  CHECK(p.ed->selected && p.ed->selected->kind == "node", "its junction selected");
}

}  // namespace

int main() {
  selects();
  roles();
  turns();
  cornersAndMove();
  zebras();
  calming();
  screen();
  if (failures) {
    std::printf("%d failures\n", failures);
    return 1;
  }
  std::printf("junction_edit_test: all passed\n");
  return 0;
}
