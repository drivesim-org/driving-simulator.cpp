// SPDX-License-Identifier: AGPL-3.0-only
/**
 * An interchange from one tap in the game (2.5.0, lane z – docs/EDITOR.md 5.5 "as built (2.5.0, lane z)"), on the
 * real map: a place near the start where a motorway's carriageways cross a road with room for a diamond; in the
 * editor, a carriageway's sheet there has "Interchange here (diamond)"; pressed: four slip roads, two of them ending in
 * merges, the signs 330.1 in the same step; Done – saved; the route planner's network leads from the road crossed
 * over a new slip road onto the motorway.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <cmath>
#include <cstdio>
#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/interchange.h"
#include "editor/tools/newroad.h"
#include "world/netindex.h"
#include "game/game.h"
#include "i18n/index.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/rules.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
#include "world/lanes.h"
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

void forgetDevice() {
  plat::localStorage().removeItem(ed::SESSION_KEY);
  patch::PatchStore store;
  while (!store.list.empty()) store.remove(store.list[0].id);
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
  if (!plat::gl::createContext("game_interchange_test", 390, 844)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
  plat::native::savedFiles.clear();
  {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 390, 844});
    dom::native::setRect(ui, {0, 0, 390, 844});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&lang=en&quality=low")));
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
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    game.settings.editorSave = "device";
    game.vehicle->getModelPosition(game.mpos.data());
    const double px = game.mpos[0], pz = game.mpos[2];
    World& world = *game.app.world;
    LaneGraph& lanes = *game.lanes;

    // --- a motorway crossing a road with room for a diamond: near the start, else where the whole map's network has
    // motorways (the car put there, so that the roads there are loaded) ---
    for (int i = 0; i < 40000 && !game.routeGraphNow(); i++) picture();
    std::optional<ed::InterchangePlan> plan;
    const Edge* carriageway = nullptr;
    const auto search = [&](double cx, double cz, double r) {
      std::vector<const Edge*> ways;
      world.edgesInBox(cx - r, cz - r, cx + r, cz + r, [&](Edge& e) {
        if (e.cls == MOTORWAY && (e.lanesF == 0) != (e.lanesB == 0)) ways.push_back(&e);
      });
      std::sort(ways.begin(), ways.end(), [&](const Edge* a, const Edge* b) { return std::hypot(a->pl.pts[0] - cx, a->pl.pts[2] - cz) < std::hypot(b->pl.pts[0] - cx, b->pl.pts[2] - cz); });
      int tried = 0, room = 0, none = 0, taken = 0;
      for (const Edge* e : ways) {
        for (const ed::Crossed& c : ed::crossingsAlong(world, *e)) {
          PolySample at;
          samplePolyline(e->pl, c.along, at);
          ed::InterchangePlan p = ed::planInterchange(world, at.x, at.z, 40);
          tried++;
          room += p.why == "room" ? 1 : 0;
          none += p.why == "crossing" ? 1 : 0;
          // (a crossing without an interchange of its own: no slip roads within 450 m)
          bool links = false;
          if (p.ok)
            world.edgesInBox(p.x - 450, p.z - 450, p.x + 450, p.z + 450, [&](Edge& l) { links = links || l.cls == MOTORWAY_LINK; });
          taken += p.ok && links ? 1 : 0;
          if (p.ok && !links) {
            plan = p;
            carriageway = e;
            break;
          }
        }
        if (plan) break;
      }
      std::printf("near (%.0f, %.0f): %zu carriageways, %d crossings tried (%d no room, %d no second carriageway, %d with slip roads already)%s\n", cx, cz, ways.size(), tried, room, none, taken, plan ? " – one found" : "");
    };
    search(px, pz, 2500);
    if (!plan && game.netIndex) {
      const NetIndex& index = *game.netIndex;
      const NetData& net = *index.net;
      std::vector<std::array<double, 3>> places;
      index.edgesInBox(px - 20000, pz - 20000, px + 20000, pz + 20000, [&](int e) {
        if (net.edgeCls[static_cast<size_t>(e)] != MOTORWAY) return;
        const double x = (net.nodeX[net.edgeA[static_cast<size_t>(e)]] + net.nodeX[net.edgeB[static_cast<size_t>(e)]]) / 2;
        const double z = (net.nodeZ[net.edgeA[static_cast<size_t>(e)]] + net.nodeZ[net.edgeB[static_cast<size_t>(e)]]) / 2;
        places.push_back({std::hypot(x - px, z - pz), x, z});
      }, true);
      std::sort(places.begin(), places.end());
      std::vector<std::array<double, 2>> tried;
      for (const auto& [d, x, z] : places) {
        if (plan || tried.size() >= 8) break;
        bool close = false;
        for (const auto& t : tried) close = close || std::hypot(t[0] - x, t[1] - z) < 2500;
        if (close) continue;
        tried.push_back({x, z});
        game.pause();
        game.teleportSpot(SpawnJson{.name = "", .x = x, .z = z, .yaw = 0, .kind = "street", .rough = false, .g = ""});
        for (int k = 0; k < 6000 && game.state != "drive"; k++) picture();
        for (int k = 0; k < 600 && !game.app.tiles->settled(); k++) picture();
        for (int k = 0; k < 60; k++) picture();
        search(x, z, 2000);
      }
    }
    CHECK(plan.has_value(), "a motorway crossing with room for a diamond near the start");
    if (!plan || !carriageway) return 1;
    std::printf("crossing at (%.0f, %.0f), %.0f m from the start, carriageway %d\n", plan->x, plan->z, std::hypot(plan->x - px, plan->z - pz), carriageway->id);
    const int way = carriageway->id;

    std::printf("- entering the editor\n");
    const double gy = game.app.tiles->heightAt(plan->x, plan->z);
    game.enterEditor(plan->x, std::isnan(gy) ? game.mpos[1] : gy, plan->z);
    CHECK(game.state == "edit" && game.editor, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 60; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    const auto settle = [&] {
      for (int i = 0; i < 3000 && ed.netBusy > 0; i++) picture();
      plat::native::wait(ed.settled());
      for (int i = 0; i < 5; i++) picture();
    };
    size_t linksBefore = 0;
    world.edgesInBox(plan->x - 600, plan->z - 600, plan->x + 600, plan->z + 600, [&](Edge& e) { linksBefore += e.cls == MOTORWAY_LINK ? 1 : 0; });
    const Edge* cw = world.edges[way];
    CHECK(cw != nullptr, "the carriageway loaded");
    if (!cw) return 1;
    PolyProjection pr;
    projectOnPolyline(cw->pl, plan->x, plan->z, pr);
    PolySample tap;
    samplePolyline(cw->pl, pr.s, tap);
    ed.others.clear();
    ed.select(ed::edgeThing(*cw, tap.x, tap.y, tap.z));
    shell.refresh();
    for (int i = 0; i < 3; i++) picture();
    const dom::El button = shell.inspector.querySelector(".ed-structure-interchange");
    CHECK(button && button.textContent() == "Interchange here (diamond)", "the carriageway's sheet offers it (\"%s\")", button ? button.textContent().c_str() : "(none)");
    if (!button) return 1;
    const size_t cursor = ed.session.cursor;
    button.click();
    settle();
    CHECK(ed.session.cursor == cursor + 1, "one step");
    std::vector<const Edge*> links;
    world.edgesInBox(plan->x - 600, plan->z - 600, plan->x + 600, plan->z + 600, [&](Edge& e) {
      if (e.cls == MOTORWAY_LINK) links.push_back(&e);
    });
    int merges = 0;
    for (const Edge* l : links) merges += l->b && l->b->ctrl == CTRL_MERGE && l->id >= static_cast<int>(game.app.map->mapEdges) ? 1 : 0;
    std::printf("slip roads near: %zu before, %zu now; %d new ones end in merges\n", linksBefore, links.size(), merges);
    // (four more – or more pieces where the new ones cross slip roads of an interchange that is there already: joined)
    CHECK(links.size() >= linksBefore + 4, "four slip roads more");
    CHECK(merges >= 2, "two of them end in merges (%d)", merges);
    {
      const ed::Step& last = ed.session.steps[ed.session.cursor - 1];
      int signs = 0;
      for (const patch::Op& o : last.ops)
        if (o.op == "add" && o.k == "sign" && o.v.at("s").isArray())
          for (const Json& c : o.v.at("s").array) signs += c.asStr() == "330.1" ? 1 : 0;
      CHECK(signs >= 2, "the signs 330.1 in the same step (%d)", signs);
    }
    // --- Done ---
    std::printf("- Done\n");
    shell.doneBtn.click();
    if (const dom::El dialog = ui.querySelector(".ed-dialog"); dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    for (int i = 0; i < 60; i++) picture();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive (%s)", game.state.c_str());
    // the route planner: from a new slip road's start (on the road crossed) onto the motorway
    {
      const RouteGraph* g = game.routeGraphNow();
      CHECK(g != nullptr, "the route planner's network");
      int found = 0;
      if (g)
        for (const Edge* l : links) {
          if (!(l->b && l->b->ctrl == CTRL_MERGE) || l->id < static_cast<int>(game.app.map->mapEdges)) continue;
          const int w0 = l->id * 2;
          if (w0 >= g->n || !(g->len[static_cast<size_t>(w0)] > 0)) continue;
          for (uint32_t k = g->first[static_cast<size_t>(w0)]; k < g->first[static_cast<size_t>(w0) + 1]; k++) {
            const int to = static_cast<int>(g->to[k]);
            const Edge* onto = world.edges[to / 2];
            found += onto && onto->cls == MOTORWAY ? 1 : 0;
          }
        }
      CHECK(found >= 2, "the planner leads from each on-ramp onto the motorway (%d)", found);
    }
  }
  forgetDevice();
  if (failures) {
    std::printf("game_interchange_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_interchange_test: ok");
  return 0;
}
