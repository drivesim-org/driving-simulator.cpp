// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The road editor's leftovers of 2.4 (lane e; docs/EDITOR.md 5.5 "As built (2.4.0)") in the game, on the real map:
 * the editor is opened where the car stands, and on a street near by with a pavement on its right
 *
 *  - a driveway is put in: the kerb is lowered there – in the world's surface (what the wheels roll on) and in the
 *    road's picture made anew (the kerb's triangles there are low);
 *  - a road text is painted ("BUS": paint in the picture made anew round it);
 *  - the road is moved a metre to its left and made a metre wider in one step (the line tool's kerb dragged): the
 *    world's road, its lanes, the traffic's paths follow;
 *  - at the junction at its end, where it ends (its cut) and its mouth over a continuous pavement;
 *  - the junction's sheet on a phone held upright begins low (the junction in sight above it) and has its grip;
 *  - undo takes all of it back.
 *
 * It needs every layer of the game (no "LINK" line) and a graphics context.  The map:
 * /home/user/driving-simulator/public/map – without it, nothing to test.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/junction.h"
#include "editor/tools/roadline.h"
#include "editor/tools/roadregen.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "world/lanes.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
#include "world/gonecheck.h"
#include "world/tilefmt.h"
#include "world/xsection.h"
#include "engine/meshacc.h"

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

/** the height above the road of the world's surface `off` metres to the left of road `e` at station `s` */
double surfaceAbove(World& world, const Edge& e, double s, double off) {
  PolySample at;
  samplePolyline(e.pl, s, at);
  const double x = at.x + at.tz * off, z = at.z - at.tx * off;
  SurfaceHit h;
  if (!world.surfaceAt(x, z, at.y + 5, h)) return -1;
  return h.y - world.edgeY(e, s, x, z);
}

/** points of a layer's overlay meshes (made anew) within `r` of (x, z) */
size_t overlayNear(Game& game, const std::string& layer, double x, double z, double r) {
  size_t near = 0;
  for (auto& entry : game.app.tiles->tiles) {
    LoadedTile& tile = *entry.second;
    const TileHeader& h = tile.header;
    for (const auto& o : tile.overlays) {
      if (o.first != layer) continue;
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
  plat::native::setViewport(390, 844, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_editor_road_leftovers_test", 390, 844)) {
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
    dom::native::setRect(canvas, {0, 0, 390, 844});
    dom::native::setRect(ui, {0, 0, 390, 844});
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

    // --- a street near by: driven both ways, a raised kerb and a pavement on its right, long enough, no bridge ---
    const Edge* found = nullptr;
    double best = 1e300;
    world.edgesInBox(px - 400, pz - 400, px + 400, pz + 400, [&](Edge& e) {
      if (e.lanesF < 1 || e.lanesB < 1 || e.len < 70 || e.a == e.b || (e.flags & (EF_BRIDGE | EF_TUNNEL)) || !(e.swR > 1.2) || !(e.kerbR > 0.1) || e.calm) return;
      if (!e.a || !e.b || e.a->stub || e.b->stub || e.b->arms.size() < 3) return;
      PolySample mid;
      samplePolyline(e.pl, e.len / 2, mid);
      const double d = std::hypot(mid.x - px, mid.z - pz);
      if (d < best) {
        best = d;
        found = &e;
      }
    });
    CHECK(found != nullptr, "a street near by");
    if (!found) return 1;
    const int street = found->id;
    const int endNode = found->b->id;
    std::printf("road %d (%s): %.0f m, %.1f m wide, pavement %.1f on the right\n", street, found->name.c_str(), found->len, found->width, found->swR);
    const auto selectStreet = [&] {
      const Edge& e = *world.edges[street];
      PolySample mid;
      samplePolyline(e.pl, e.len / 2, mid);
      ed.others.clear();
      ed.select(ed::edgeThing(e, mid.x, mid.y, mid.z));
    };
    selectStreet();
    const double len = found->len, w0 = found->width;
    const size_t textsBefore = found->roadTexts.size();
    const int mouthBefore = found->mouth;
    const double s = std::round((len / 2 - 8) * 100) / 100;
    const double off = -(found->width / 2 + 0.1);
    const double before = surfaceAbove(world, *found, s, off);

    // --- a driveway ---
    CHECK(ed.addRoadFeature("driveway", s, -1), "a driveway on the right");
    settle();
    const Edge* e = world.edges[street];
    CHECK(e && e->xr && e->xr->dw && e->xr->dw->size() == 2, "the world's road has it");
    if (!e) return 1;
    const double after = surfaceAbove(world, *e, s, off);
    CHECK(before > 0.09 && after >= 0 && after < 0.06, "the kerb lowered there: %.3f m above the road, %.3f before", after, before);
    CHECK(surfaceAbove(world, *e, s + 12, off) > 0.09, "beside it as high as it was");
    {
      // (the kerb's triangles made anew are low there)
      ed::RoadRegen* rr = ed.roadRegen();
      double top = -1;
      if (rr && rr->made())
        for (const auto& t : rr->made()->tiles) {
          const gen::MeshAcc& m = t->ground;
          PolyProjection pr;
          for (size_t i = 0; i * 3 + 2 < m.pos.size(); i++) {
            if (static_cast<int>(m.a8[i]) != GM_KERB) continue;
            projectOnPolyline(e->pl, m.pos[i * 3], m.pos[i * 3 + 2], pr);
            if (pr.off > 0 || pr.d2 > 400 || std::abs(pr.s - s) > 1.2) continue;
            top = std::max(top, m.pos[i * 3 + 1] - world.edgeY(*e, pr.s, m.pos[i * 3], m.pos[i * 3 + 2]));
          }
        }
      CHECK(top >= 0 && top < 0.05, "the kerb drawn low there (%.3f)", top);
    }

    // --- a road text ---
    selectStreet();
    const double ts = std::round((len / 2 + 10) * 100) / 100;
    CHECK(ed.addRoadFeature("text", ts, -1), "a road text");
    settle();
    e = world.edges[street];
    CHECK(e && e->roadTexts.size() == textsBefore + 1, "the world's road has it");
    {
      PolySample at;
      samplePolyline(e->pl, ts, at);
      const size_t paint = overlayNear(game, "mark", at.x, at.z, 3);
      CHECK(paint >= 12, "painted (%zu points of paint round it)", paint);
    }

    // --- moved a metre to its left and a metre wider, in one step ---
    selectStreet();
    std::vector<double> line = ed::shiftedLine(e->pl.pts, 1, ed::shiftRamp(e->cutA), ed::shiftRamp(e->cutB));
    PolySample m0;
    samplePolyline(e->pl, e->len / 2, m0);
    const size_t steps = ed.session.cursor;
    CHECK(ed.fitRoad(line, w0 + 1), "moved and widened");
    settle();
    e = world.edges[street];
    CHECK(e && std::abs(e->width - (w0 + 1)) < 0.02, "a metre wider (%.2f)", e ? e->width : 0.0);
    CHECK(ed.session.cursor == steps + 1, "one step");
    if (!e) return 1;
    {
      PolyProjection pr;
      projectOnPolyline(e->pl, m0.x, m0.z, pr);
      CHECK(std::abs(pr.off + 1) < 0.05, "the old middle a metre to the right of the new line (%.2f)", pr.off);
      const LaneGraph::EdgeLanes* el = game.lanes->edgeLanes[street];
      CHECK(el && !el->fwd.empty() && !el->back.empty(), "its lanes are there");
    }

    // --- the junction at its end: where it ends, its mouth ---
    CHECK(ed.selectJunction(endNode), "the junction at its end");
    {
      const Node* n = world.nodes[endNode];
      int arm = -1;
      for (size_t i = 0; n && i < n->arms.size(); i++)
        if (n->arms[i]->edge->id == street) arm = static_cast<int>(i);
      CHECK(arm >= 0, "its arm");
      if (arm >= 0) {
        const double cut0 = world.edges[street]->cutB;
        CHECK(ed.setArmCut(arm, cut0 + 1.5), "it ends 1.5 m further out");
        settle();
        CHECK(std::abs(world.edges[street]->cutB - (cut0 + 1.5)) < 0.02, "the world's cut (%.2f → %.2f)", cut0, world.edges[street]->cutB);
        ed.selectJunction(endNode);
        CHECK(ed.setArmMouth(arm, mouthBefore == 0), "over a continuous pavement (or no more)");
        settle();
        CHECK(world.edges[street]->mouth == (mouthBefore == 0 ? 1 : 0), "the road's mouth");
      }
    }
    // the sheet on a phone held upright: low, with its grip
    ed.selectJunction(endNode);
    game.editorShell->refresh();
    for (int i = 0; i < 3; i++) picture();
    const dom::El sheet = game.editorShell->inspector;
    CHECK(sheet.hasClass("ed-low") && sheet.hasClass("ed-tall") && sheet.querySelector(".ed-sheet-grip"), "the junction's sheet begins low, with its grip");
    if (const dom::El tab = sheet.querySelector(".ed-jn-tab-corners")) tab.click();
    for (int i = 0; i < 3; i++) picture();
    CHECK(game.editorShell->inspector.querySelectorAll(".ed-jn-cut").size() >= 3, "where each road ends, in its tab");

    // --- all undone ---
    while (ed.undo()) settle();
    e = world.edges[street];
    CHECK(e && std::abs(e->width - w0) < 0.01 && e->roadTexts.size() == textsBefore && (!e->xr || !e->xr->dw) && e->mouth == mouthBefore, "as the map has it again");
    if (e) CHECK(std::abs(surfaceAbove(world, *e, s, off) - before) < 0.01, "the kerb raised again");
    game.editorShell->leaveBtn.click();
    if (const dom::El dialog = ui.querySelector(".ed-dialog"); dialog && !dialog.hidden()) dialog.querySelectorAll(".ed-btn")[1].click();
    for (int i = 0; i < 20; i++) picture();
  }
  if (failures) {
    std::printf("%d failures\n", failures);
    return 1;
  }
  std::printf("game_editor_road_leftovers_test: all passed\n");
  return 0;
}
