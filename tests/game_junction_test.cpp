// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The junction view and the strip along a road in the game, on the real map (slice R3 of docs/EDITOR.md 5.5 (c),
 * (d)): the editor is opened where the car stands, and
 *
 *  - at a junction of right before left or of signs near by, who gives way changes: the main road's arms get
 *    priority, the others give way – the world's junction, the lanes' conflicts (the traffic obeys) and the signs
 *    at its arms follow (posts with 205 / 306 in the step);
 *  - on a street near by a zebra crossing is added: the world has it, it is drawn (white stripes in the road's
 *    picture made anew), a person waits at it and a car of the traffic coming stops until they are over;
 *  - undo takes all of it back.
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
#include "editor/tools/junction.h"
#include "editor/tools/roadregen.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/pedestrians.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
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

std::optional<bool> yieldsTo(const Connector* a, const Connector* b) {
  if (!a || !b) return std::nullopt;
  for (const Conflict& k : a->conflicts)
    if (k.other == b) return k.yield;
  return std::nullopt;
}

/** a path through junction `n` from arm `from` (straight on if there is one, else any) */
const Connector* pathFrom(const LaneGraph& g, const Node& n, const Arm& from) {
  const LaneGraph::EdgeLanes* el = g.edgeLanes[from.edge->id];
  if (!el) return nullptr;
  // (who comes on this arm drives towards the junction: along the road if it ends here)
  const std::vector<Lane*>& lanes = from.out ? el->back : el->fwd;
  const Connector* any = nullptr;
  for (const Lane* l : lanes)
    for (const Connector* c : l->out) {
      if (c->node != &n) continue;
      if (c->turn == TURN_STRAIGHT) return c;
      if (!any) any = c;
    }
  return any;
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
  if (!plat::gl::createContext("game_junction_test", 800, 450)) {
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
    CHECK(game.canEdit(), "the editor may be opened");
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

    // --- a junction near by: four arms (or three), all of them driven both ways, not with lights ---
    const Node* jn = nullptr;
    double best = 1e300;
    world.nodesInBox(px - 400, pz - 400, px + 400, pz + 400, [&](Node& n) {
      if (n.stub || n.arms.size() < 3 || n.ctrl == CTRL_SIGNALS || n.ctrl == CTRL_ROUNDABOUT || n.ctrl == CTRL_MERGE || n.sc >= 0) return;
      for (const Arm* a : n.arms)
        if (!a->isApproach || !a->isExit || a->edge->len < 25 || a->edge->a == a->edge->b) return;
      const double d = std::hypot(n.x - px, n.z - pz) - (n.arms.size() == 4 ? 150 : 0);
      if (d < best) {
        best = d;
        jn = &n;
      }
    });
    CHECK(jn != nullptr, "a junction near by");
    if (!jn) return 1;
    const int id = jn->id;
    std::printf("junction %d (%zu arms, control %d) at %.0f %.0f\n", id, jn->arms.size(), jn->ctrl, jn->x, jn->z);
    // the main road: the two arms that lie most nearly opposite each other
    size_t m0 = 0, m1 = 1;
    {
      double straightest = -2;
      for (size_t i = 0; i < jn->arms.size(); i++)
        for (size_t j = i + 1; j < jn->arms.size(); j++) {
          const double c = -(jn->arms[i]->dx * jn->arms[j]->dx + jn->arms[i]->dz * jn->arms[j]->dz);
          if (c > straightest) {
            straightest = c;
            m0 = i;
            m1 = j;
          }
        }
    }
    const size_t side = [&] {
      for (size_t i = 0; i < jn->arms.size(); i++)
        if (i != m0 && i != m1) return i;
      return size_t(0);
    }();
    CHECK(ed.selectJunction(id) && ed.selected && ed.selected->kind == "node", "the junction selected");
    const size_t stepsBefore = ed.session.steps.size();
    std::vector<int> rolesBefore;
    for (const Arm* a : jn->arms) rolesBefore.push_back(a->role);
    const int ctrlBefore = jn->ctrl;
    // (the junction is made anew with each change: `jn` is not looked at again)
    const size_t armCount = jn->arms.size();
    for (size_t i = 0; i < armCount; i++) {
      const int role = i == m0 || i == m1 ? ROLE_PRIORITY : ROLE_YIELD;
      ed.selectJunction(id);
      ed.setArmRole(static_cast<int>(i), role);
      settle();
    }
    const Node* n = world.nodes[id];
    CHECK(n && !n->stub, "the junction is there");
    if (!n || n->stub) return 1;
    CHECK(n->arms[m0]->role == ROLE_PRIORITY && n->arms[m1]->role == ROLE_PRIORITY && n->arms[side]->role == ROLE_YIELD && n->ctrl == CTRL_SIGNS, "the world's junction has the roles (control %d)", n->ctrl);
    // the traffic obeys: a path from the side road gives way to a path along the main road it meets
    {
      const Connector* fromSide = pathFrom(*game.lanes, *n, *n->arms[side]);
      bool gives = false, takes = false;
      for (size_t k : {m0, m1}) {
        const Connector* main = pathFrom(*game.lanes, *n, *n->arms[k]);
        if (yieldsTo(fromSide, main) == std::optional<bool>(true)) gives = true;
        if (yieldsTo(main, fromSide) == std::optional<bool>(true)) takes = true;
      }
      CHECK(fromSide && gives && !takes, "who comes from the side road gives way to the main road – not the other way round");
    }
    // the signs followed: posts with 306 / 205 (or a plate changed) in the steps
    {
      int signs = 0;
      for (size_t s = stepsBefore; s < ed.session.steps.size(); s++)
        for (const patch::Op& o : ed.session.steps[s].ops)
          if ((o.op == "add" && o.k == "sign") || (o.t.k == "sign")) signs++;
      std::printf("%d sign change(s) with the roles\n", signs);
      CHECK(signs >= 2, "the signs at its arms follow (%d)", signs);
    }

    // --- a zebra crossing along one of its main arms ---
    const int street = n->arms[m0]->edge->id;
    {
      const Edge& e = *world.edges[street];
      PolySample mid;
      samplePolyline(e.pl, e.len / 2, mid);
      ed.others.clear();
      ed.select(ed::edgeThing(e, mid.x, mid.y, mid.z));
    }
    const Edge* e = world.edges[street];
    const size_t xBefore = e->xings.size();
    const double at = std::round(e->len / 2 * 100) / 100;
    CHECK(ed.addRoadFeature("zebra", at), "a zebra on %s", e->name.c_str());
    settle();
    e = world.edges[street];
    const CrossingJson* zebra = nullptr;
    for (const CrossingJson& c : e->xings)
      if (c.k == XING_ZEBRA && std::abs(c.s - at) < 0.05) zebra = &c;
    CHECK(e->xings.size() == xBefore + 1 && zebra, "the world's road has it");
    if (!zebra) return 1;
    PolySample zp;
    samplePolyline(e->pl, zebra->s, zp);
    // drawn: white paint across the road there in the picture made anew
    {
      size_t near = 0;
      for (auto& entry : game.app.tiles->tiles) {
        LoadedTile& tile = *entry.second;
        const TileHeader& h = tile.header;
        for (const auto& o : tile.overlays) {
          if (o.first != "mark") continue;
          const AttrPtr pos = o.second->geometry->position();
          for (size_t i = 0; i * 3 + 2 < pos->length(); i++) {
            const double x = h.cx + pos->at(i * 3) * POS_XZ_SCALE, z = h.cz + pos->at(i * 3 + 2) * POS_XZ_SCALE;
            if (std::hypot(x - zp.x, z - zp.z) < e->width / 2 + zebra->w / 2) near++;
          }
        }
      }
      CHECK(near >= 8, "the stripes are drawn (%zu points of paint there)", near);
    }
    // a person wants over it; a car of the traffic comes
    for (int i = 0; i < 5; i++) picture();
    Traffic& traffic = *game.traffic;
    Edge& road = *world.edges[street];
    WalkerOptions wo;
    wo.look = 7;
    wo.age = AGE::ADULT;
    wo.bold = false;
    wo.pace = 1.3;
    wo.idle = 0;
    wo.goal = WalkerOptions::Goal{&road, -1, zebra->s + 8, ""};
    Walker* w = road.swL > 0 && road.swR > 0 ? traffic.crowd->add(road, 1, zebra->s - 10, 1, wo) : nullptr;
    std::printf("road %d (%s): %.0f m, pavements %.1f / %.1f\n", street, road.name.c_str(), road.len, road.swL, road.swR);
    CHECK(w != nullptr, "a person on its pavement");
    if (w) {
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
      bool waited = false, crossed = false, overWhileOn = false, passed = false;
      double minV = 99;
      const auto stationOf = [&](const TrafficCar* c) {
        PolyProjection pr;
        projectOnPolyline(road.pl, c->x, c->z, pr);
        return pr.s;
      };
      const double dt = 1.0 / 30;
      for (double t = 0; t < 90; t += dt) {
        game.signals->update(dt);
        traffic.update(dt, player);
        if (w->crossing == zebra && (w->state == "wait" || w->state == "cross")) waited = true;
        if (w->crossing == zebra && w->state == "cross") crossed = true;
        if (!car && waited) {
          const LaneGraph::EdgeLanes* el = game.lanes->edgeLanes[street];
          if (el && !el->fwd.empty()) car = traffic.addCar(*el->fwd[0], std::max(0.0, zebra->s - 45));
        }
        if (car) {
          const double ahead = stationOf(car) - zebra->s;
          if (w->state == "cross" && ahead > -1 && ahead < 2) overWhileOn = true;
          if (w->crossing == zebra && (w->state == "cross" || w->waited > 0.3)) minV = std::min(minV, car->v);
          if (ahead > 5) passed = true;
        }
        if (crossed && w->state != "cross" && passed) break;
      }
      CHECK(waited && crossed, "they crossed at the new zebra crossing (state %s)", w->state.c_str());
      CHECK(car != nullptr, "a car came");
      CHECK(minV < 0.5, "it stopped for them (slowest %.2f m/s)", minV);
      CHECK(!overWhileOn, "it did not drive over the crossing while they were on it");
      CHECK(passed, "and drove on afterwards");
    }

    // --- all undone ---
    while (ed.undo()) settle();
    n = world.nodes[id];
    e = world.edges[street];
    {
      bool same = n && n->ctrl == ctrlBefore && n->arms.size() == rolesBefore.size();
      for (size_t i = 0; same && i < rolesBefore.size(); i++) same = n->arms[i]->role == rolesBefore[i];
      CHECK(same, "the junction's roles as the map has them again");
    }
    CHECK(e && e->xings.size() == xBefore, "the zebra is gone again");
    game.editorShell->leaveBtn.click();
    if (const dom::El dialog = ui.querySelector(".ed-dialog"); dialog && !dialog.hidden()) dialog.querySelectorAll(".ed-btn")[1].click();
    for (int i = 0; i < 20; i++) picture();
  }
  if (failures) {
    std::printf("%d failures\n", failures);
    return 1;
  }
  std::printf("game_junction_test: all passed\n");
  return 0;
}
