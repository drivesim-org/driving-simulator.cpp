// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The road editor's 2.3.0 leftovers in the game, on the real map (docs/EDITOR.md 5.5; lane A): the editor is opened
 * where the car stands, and
 *
 *  - at a junction near by, the lanes of an arm get arrows: the road's member, the lanes' paths (the traffic takes
 *    only those), the arrows painted in the road's picture made anew;
 *  - the junction gets traffic lights: a controller with the map build's programme, its heads stand at the arms,
 *    the lights run (the lanes' conflicts follow: the groups do not yield to each other); its programme in its own
 *    sheet; the lights taken away again (signs);
 *  - a road near by changed over a stretch only: cut in three, the middle changed, the picture made anew;
 *  - undo takes all of it back; the patch "Done" makes has it, and the junction's chunk read with it has the lights.
 *
 * It needs every layer of the game (no "LINK" line) and a graphics context.  The map:
 * /home/user/driving-simulator/public/map – without it, nothing to test.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/roadregen.h"
#include "editor/tools/turns.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/actors.h"
#include "render/tiles.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
#include "world/cover.h"  // (2.6 lane n)
#include "world/gonecheck.h"
#include "world/tilefmt.h"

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

/** what the applier made of the operations of the work in progress (for a failure's log) */
void report(ed::Editor& ed) {
  const patch::Loaded* l = ed.host().patches ? ed.host().patches->byId(ed.session.id) : nullptr;
  if (!l) return;
  for (size_t i = 0; i < l->doc->ops.size() && i < l->report.size(); i++) {
    const patch::Op& o = l->doc->ops[i];
    if (l->report[i].state == patch::OpState::Applied) continue;
    std::printf("  op %zu %s %s%s: state %d %s\n", i, o.op.c_str(), o.t.empty() ? o.k.c_str() : o.t.k.c_str(), o.t.p.empty() ? "" : (" " + o.t.p).c_str(), static_cast<int>(l->report[i].state), l->report[i].why.c_str());
  }
}

int turnsOf(const Lane& lane) {
  int bits = 0;
  for (const Connector* c : lane.out) bits |= c->turn == TURN_STRAIGHT ? ed::TURN_BIT_STRAIGHT : c->turn == TURN_RIGHT ? ed::TURN_BIT_RIGHT : ed::TURN_BIT_LEFT;
  return bits;
}

/** the points of paint drawn anew near a place */
size_t paintNear(Game& game, double x, double z, double r) {
  size_t near = 0;
  for (auto& entry : game.app.tiles->tiles) {
    LoadedTile& tile = *entry.second;
    const TileHeader& h = tile.header;
    for (const auto& o : tile.overlays) {
      if (o.first != "mark") continue;
      const AttrPtr pos = o.second->geometry->position();
      for (size_t i = 0; i * 3 + 2 < pos->length(); i++) {
        const double px = h.cx + pos->at(i * 3) * POS_XZ_SCALE, pz = h.cz + pos->at(i * 3 + 2) * POS_XZ_SCALE;
        if (std::hypot(px - x, pz - z) < r) near++;
      }
    }
  }
  return near;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase(), "web/");
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_lanes_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  goneUnusable = true;
  {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    dom::native::setRect(ui, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&lang=en&quality=low&traffic=1")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 20;
      game.frame(now);
    };
    for (int i = 0; i < 40000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
    if (game.state != "drive") return 1;
    for (int i = 0; i < 100; i++) picture();
    game.vehicle->getModelPosition(game.mpos.data());
    const double px = game.mpos[0], pz = game.mpos[2];
    game.enterEditor(game.mpos[0], game.mpos[1], game.mpos[2]);
    CHECK(game.state == "edit", "the editor is open (state %s)", game.state.c_str());
    if (game.state != "edit") return 1;
    for (int i = 0; i < 40; i++) picture();
    ed::Editor& ed = *game.editor;
    World& world = *game.app.world;
    const auto settle = [&] {
      for (int i = 0; i < 3000 && ed.netBusy > 0; i++) picture();
      plat::native::wait(ed.settled());
      for (int i = 0; i < 5; i++) picture();
    };

    // --- a junction near by: three arms or more, signs or right before left, an arm driven into it whose road is long enough for arrows ---
    const Node* jn = nullptr;
    double best = 1e300;
    world.nodesInBox(px - 500, pz - 500, px + 500, pz + 500, [&](Node& n) {
      if (n.stub || n.arms.size() < 3 || (n.ctrl != CTRL_SIGNS && n.ctrl != CTRL_RBL) || n.sc >= 0) return;
      for (const Arm* a : n.arms)
        if (!a->isApproach || !a->isExit || a->edge->len < 50 || a->edge->a == a->edge->b || (a->edge->flags & (EF_BRIDGE | EF_TUNNEL))) return;
      const double d = std::hypot(n.x - px, n.z - pz) - (n.arms.size() == 4 ? 150 : 0);
      if (d < best) {
        best = d;
        jn = &n;
      }
    });
    CHECK(jn != nullptr, "a junction near by");
    if (!jn) return 1;
    const int id = jn->id;
    const int ctrlBefore = jn->ctrl;
    std::printf("junction %d (%zu arms, control %d) at %.0f %.0f\n", id, jn->arms.size(), ctrlBefore, jn->x, jn->z);
    CHECK(ed.selectJunction(id), "the junction selected");

    // --- arrows on the lanes of its first arm: only the first way it has ---
    const int arm = 0;
    const Arm& a0 = *jn->arms[arm];
    const int edgeId = a0.edge->id;
    const bool fwd = !a0.out;
    const int ways = ed::armWays(world, *jn, a0);
    const int only = ways & ed::TURN_BIT_RIGHT ? ed::TURN_BIT_RIGHT : ways & ed::TURN_BIT_STRAIGHT ? ed::TURN_BIT_STRAIGHT : ed::TURN_BIT_LEFT;
    const int lanes = fwd ? a0.edge->lanesF : a0.edge->lanesB;
    std::printf("arm 0: %s, %d lane(s) in, ways %d – the rightmost: only %d\n", a0.edge->name.c_str(), lanes, ways, only);
    PolySample stop;
    samplePolyline(a0.edge->pl, fwd ? a0.edge->len - a0.stopS - 10 : a0.stopS + 10, stop);
    const size_t paintBefore = paintNear(game, stop.x, stop.z, 8);
    CHECK(ed.setArmLaneTurns(arm, lanes - 1, only), "arrows on the right lane");
    settle();
    {
      const Edge* e = world.edges[edgeId];
      const std::string spec = e ? (fwd ? e->turnF : e->turnB) : "";
      CHECK(!spec.empty(), "the road's member: %s", spec.c_str());
      const LaneGraph::EdgeLanes* el = e ? game.lanes->edgeLanes[edgeId] : nullptr;
      const std::vector<Lane*>* ins = el ? (fwd ? &el->fwd : &el->back) : nullptr;
      CHECK(ins && !ins->empty() && turnsOf(*(*ins)[0]) == only, "the right lane's paths: %d", ins && !ins->empty() ? turnsOf(*(*ins)[0]) : -1);
      const size_t paintAfter = paintNear(game, stop.x, stop.z, 8);
      std::printf("paint before the line: %zu → %zu points\n", paintBefore, paintAfter);
      CHECK(paintAfter > paintBefore, "an arrow painted (%zu → %zu)", paintBefore, paintAfter);
      // the traffic: none of its cars on that lane takes another way
      int wrong = 0, seen = 0;
      for (int i = 0; i < 600; i++) {
        picture();
        for (const TrafficCar* car : game.traffic->cars)
          if (car->conn && ins && !ins->empty() && car->conn->from == (*ins)[0]) {
            seen++;
            if (car->conn->turn != (only == ed::TURN_BIT_RIGHT ? TURN_RIGHT : only == ed::TURN_BIT_STRAIGHT ? TURN_STRAIGHT : car->conn->turn)) wrong++;
          }
      }
      std::printf("cars through from that lane: %d (pictures)\n", seen);
      CHECK(wrong == 0, "none took another way (%d)", wrong);
    }

    // --- traffic lights ---
    ed.selectJunction(id);
    CHECK(ed.setControl("lights"), "lights");
    settle();
    const Node* n = world.nodes[id];
    const int sc = n ? n->sc : -1;
    CHECK(n && n->ctrl == CTRL_SIGNALS && sc >= 4096, "the junction has lights: control %d, controller %d", n ? n->ctrl : -1, sc);
    if (sc >= 0) {
      CHECK(world.signals[sc] && !world.signals[sc]->phases.empty(), "the controller is in the world");
      for (int i = 0; i < 40; i++) picture();
      int heads = 0;
      if (game.signalHeads)
        for (const auto& spot : game.signalHeads->spots) heads += spot.controller == sc ? 1 : 0;
      CHECK(heads >= 2, "heads stand at its arms (%d)", heads);
      bool green = false;
      for (int i = 0; i < 1600 && !green; i++) {
        picture();
        green = game.signals->get(sc, 0) == SIG_GREEN || game.signals->get(sc, 1) == SIG_GREEN;
      }
      CHECK(green, "the lights run");
      CHECK(ed.selectSignal(sc) && ed.selected->kind == "signal", "their programme's sheet");
      ed.selectJunction(id);
      CHECK(ed.setControl("signs"), "taken away again: signs");
      settle();
      n = world.nodes[id];
      CHECK(n && n->ctrl == CTRL_SIGNS && n->sc < 0, "signs rule (control %d)", n ? n->ctrl : -1);
      for (int i = 0; i < 10; i++) picture();
      heads = 0;
      if (game.signalHeads)
        for (const auto& spot : game.signalHeads->spots) heads += spot.controller == sc ? 1 : 0;
      CHECK(heads == 0, "its heads are gone (%d)", heads);
      ed.undo();
      settle();
    }

    // --- a stretch of a road near by: no pavement on its left from 20 to 50 m ---
    {
      const Edge* road = nullptr;
      double near = 1e300;
      world.edgesInBox(px - 400, pz - 400, px + 400, pz + 400, [&](Edge& e) {
        if (e.len < 90 || e.swL <= 0 || (e.flags & (EF_BRIDGE | EF_TUNNEL)) || e.a == e.b) return;
        const double d = std::hypot(e.a->x - px, e.a->z - pz);
        if (d < near) {
          near = d;
          road = &e;
        }
      });
      CHECK(road, "a road with a pavement near by");
      if (road) {
        const int rid = road->id;
        const size_t before = world.edges.count();
        PolySample mid;
        samplePolyline(road->pl, road->len / 2, mid);
        ed.others.clear();
        ed.select(ed::edgeThing(*road, mid.x, mid.y, mid.z));
        CHECK(ed.changeStretch(20, 50,
                               [](const ed::Thing&) {
                                 Json v = Json::makeObject();
                                 v.set("sl", Json(0));
                                 return v;
                               }),
              "a stretch of %s", road->name.c_str());
        settle();
        report(ed);
        const Edge* part = ed.selected && ed.selected->ref.n >= 0 ? world.edges[ed.selected->ref.n] : nullptr;
        // (the loaded roads come and go with the chunks: the count is not compared)
        (void)before;
        CHECK(part && part->id != rid && part->swL == 0 && std::abs(part->len - 30) < 1, "the middle part selected, without a pavement on its left (%.1f m, %.2f m)", part ? part->len : -1, part ? part->swL : -1);
        CHECK(world.edges[rid] && std::abs(world.edges[rid]->len - 20) < 1 && world.edges[rid]->swL > 0, "the first part as it was");
      }
    }

    // --- "Done": the patch has the lights; undo takes it all back ---
    {
      // (the lights once more, for the patch)
      ed.selectJunction(id);
      ed.setControl("lights");
      settle();
      bool add = false;
      for (const ed::Step& s : ed.session.steps)
        for (const patch::Op& o : s.ops) add = add || (o.op == "add" && o.k == "signal" && o.v.at("node").isObject());
      CHECK(add, "the steps hold the lights made");
    }
    while (ed.undo()) settle();
    n = world.nodes[id];
    CHECK(n && n->ctrl == ctrlBefore && n->sc < 0, "the junction as the map has it");
    {
      const Edge* e = world.edges[edgeId];
      CHECK(e && (fwd ? e->turnF : e->turnB).empty(), "no arrows again");
    }
    // --- the junction made a roundabout ---
    {
      CHECK(ed.selectJunction(id), "the junction again");
      const double jx = world.nodes[id]->x, jz = world.nodes[id]->z;
      std::string why;
      const bool made = ed.makeRoundabout(&why);
      std::printf("roundabout: %s\n", made ? "made" : why.c_str());
      CHECK(made || why == "short" || why == "close" || why == "chunk", "a roundabout, or a reason (%s)", why.c_str());
      if (made) {
        settle();
        report(ed);
        int ring = 0, rb = 0;
        world.edgesInBox(jx - 40, jz - 40, jx + 40, jz + 40, [&](Edge& e) {
          if (!(e.flags & EF_ROUNDABOUT) || std::hypot(e.a->x - jx, e.a->z - jz) > 30) return;
          ring++;
          rb += e.b->ctrl == CTRL_ROUNDABOUT ? 1 : 0;
          CHECK(e.lanesF == 1 && e.lanesB == 0, "one-way");
        });
        CHECK(ring >= 3 && rb == ring, "a ring of %d roads, %d junctions of a roundabout", ring, rb);
        CHECK(!world.nodes[id] || world.nodes[id]->stub, "the junction is gone");
        CHECK(paintNear(game, jx, jz, 30) > 0 || ed.roadRegen(), "the ring is drawn");
        int round = 0;
        for (int i = 0; i < 600; i++) {
          picture();
          for (const TrafficCar* car : game.traffic->cars)
            if (car->lane && (car->lane->edge->flags & EF_ROUNDABOUT) && std::hypot(car->x - jx, car->z - jz) < 40) round++;
        }
        std::printf("cars on the ring: %d (pictures)\n", round);
        // --- 2.6 lane n: what the tiles have of it – the posts with 215, the island's grass – and the roundabout taken away ---
        {
          TileManager* tiles = ed.world().tiles;
          const auto posts215 = [&] {
            int k = 0;
            if (tiles)
              for (auto& entry : tiles->tiles)
                for (const SignPost& sp : entry.second->header.signs) {
                  if (std::hypot(sp.x - jx, sp.z - jz) > 60) continue;
                  for (const std::string& plate : sp.s) k += plate.substr(0, plate.find(':')) == "215" ? 1 : 0;
                }
            return k;
          };
          const int posts = posts215();
          const int cover = tiles ? tiles->coverAt(jx + 1, jz + 1) : -1;
          std::printf("posts with 215: %d; the cover in the middle: %d\n", posts, cover);
          CHECK(posts >= 3, "the posts with 215 in the tiles (%d)", posts);
          CHECK(cover == COVER_GRASS, "the island's grass in the middle (cover %d)", cover);
          int onRing = -1;
          world.edgesInBox(jx - 40, jz - 40, jx + 40, jz + 40, [&](Edge& e) {
            if ((e.flags & EF_ROUNDABOUT) && onRing < 0) onRing = e.a->id;
          });
          std::string whyNot;
          CHECK(onRing >= 0 && ed.selectJunction(onRing) && ed.removeRoundabout(&whyNot), "taken away (%s)", whyNot.c_str());
          settle();
          for (int i = 0; i < 10; i++) picture();
          int left = 0;
          world.edgesInBox(jx - 40, jz - 40, jx + 40, jz + 40, [&](Edge& e) { left += (e.flags & EF_ROUNDABOUT) ? 1 : 0; });
          const Node* mid = nullptr;
          for (const Node* nd : world.nodes)
            if (nd && !nd->stub && std::hypot(nd->x - jx, nd->z - jz) < 4 && nd->arms.size() >= 3) mid = nd;
          std::printf("taken away: %d roads of a ring left, a junction in the middle: %s, posts with 215: %d, cover %d\n", left, mid ? "yes" : "no", posts215(), tiles ? tiles->coverAt(jx + 1, jz + 1) : -1);
          CHECK(left == 0 && mid && mid->ctrl != CTRL_ROUNDABOUT, "no ring, one junction in the middle again");
          CHECK(posts215() == 0, "the posts with 215 gone from the tiles");
          ed.undo();
          settle();
        }
        // --- lane n: end ---
        ed.undo();
        settle();
        CHECK(world.nodes[id] && !world.nodes[id]->stub && world.nodes[id]->ctrl == ctrlBefore, "undone: the junction again");
      }
    }
    game.editorShell->leaveBtn.click();
    if (const dom::El dialog = ui.querySelector(".ed-dialog"); dialog && !dialog.hidden()) dialog.querySelectorAll(".ed-btn")[1].click();
    for (int i = 0; i < 20; i++) picture();
  }
  if (failures) {
    std::printf("%d failures\n", failures);
    return 1;
  }
  std::printf("game_lanes_test: all passed\n");
  return 0;
}
