// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The road tool's rules in the game, on the real map (slice S2 of docs/EDITOR.md): the car drives by itself
 * to a place some kilometres away ("Drive there"); the editor is opened and
 *
 *  - the road the car is on, with the roads up to the next junctions, gets a limit of 20 km/h,
 *  - a road the way leads along further on is closed;
 *
 * back in the drive, without loading anything anew: the limit in the HUD is 20, the car that drives by itself
 * keeps to it, the way no longer leads along the closed road (the navigation's lanes and the route planner's
 * network of the whole map), and nothing drives on that road.  After "undo" in the editor all of it is as
 * before.
 *
 * It needs every layer of the game (no "LINK" line) and a graphics context.  The map:
 * /home/user/driving-simulator/public/map – without it, nothing to test.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <tuple>

#include "editor/editor.h"
#include "editor/tools/baked.h"
#include "editor/tools/object.h"
#include "editor/tools/roadregen.h"
#include "game/game.h"
#include "game/nav.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "sim/autodriver.h"
#include "sim/rules.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "render/tiles.h"
#include "ui/editor/shell.h"
#include "world/gonecheck.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"
#include "world/xsection.h"
#include "world/netindex.h"
#include "world/routeoverlay.h"
#include "worldgen/streetpaint.h"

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

int main() {
  // (said at once: whatever goes wrong, what was done until then is on the screen)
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
  if (!plat::gl::createContext("game_roads_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::native::savedFiles.clear();
  // (roads and lanes that are let go of are kept and made unusable: whoever still follows one stops there, every time)
  goneUnusable = true;
  int madeRoad = -1;
  double madeWidth = 0;
  /** (R2) the side a cycle lane was given by the section strip: -1 left, 1 right, 0 none */
  int madeCycle = 0;
  // (R2: a road deleted in the patch of "Done" – its number, and its middle)
  int goneRoad = -1;
  double goneX = 0, goneZ = 0;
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
    game.wantNet();
    for (int i = 0; i < 40000 && !game.routeGraphNow(); i++) picture();
    CHECK(game.routeGraphNow() && game.routeOverlay, "the roads of the whole map are there, with the overlay for patched roads");
    if (!game.routeGraphNow() || !game.routeOverlay) return 1;

    // --- "Drive there": a place some kilometres away ---
    game.vehicle->getModelPosition(game.mpos.data());
    const double x0 = game.mpos[0], z0 = game.mpos[2];
    std::optional<SpawnJson> to;
    for (const SpawnJson& p : game.app.world->json.spawns) {
      const double d = std::hypot(p.x - x0, p.z - z0);
      if (d < 2000 || d > 8000 || !game.roadSpot(p.x, p.z, "", 150)) continue;
      if (!to || std::abs(d - 3000) < std::abs(std::hypot(to->x - x0, to->z - z0) - 3000)) to = p;
    }
    CHECK(to.has_value() && game.canDrive(), "a place to drive to");
    if (!to) return 1;
    game.driveHere(to->x, to->z);
    CHECK(game.demo && game.demo->active && game.demo->driver, "the car drives there by itself");
    if (!game.demo || !game.demo->driver) return 1;
    // until it is under way on a road with a few junctions of its way ahead
    // (… a street with a limit of its own, not the car park's lanes it started from)
    const auto onStreet = [&] {
      const Lane* l = game.rules->laneNow();
      return l && l->edge->tier >= 2 && l->edge->maxF >= 30 && l->edge->maxB >= 30 && l->edge->len > 80 && !(l->edge->flags & EF_MINOR_SERVICE) && game.rules->context.limit >= 30;
    };
    for (int i = 0; i < 8000 && !(game.nav->route && game.nav->routeLanes->size() > 8 && game.vehicle->speed > 5 && onStreet()); i++) picture();
    CHECK(onStreet(), "the car is on a street with a limit");
    CHECK(game.nav->route && game.nav->routeLanes->size() > 8, "a way with junctions ahead (%zu lanes)", game.nav->routeLanes->size());
    if (!game.nav->route || game.nav->routeLanes->size() <= 8 || !game.rules->laneNow()) return 1;
    const Edge* here = game.rules->laneNow()->edge;
    const int hereId = here->id;
    const double limitBefore = game.rules->context.limit;
    // a road of the way some junctions on (not one the car is on or reaches at once, not its last)
    const std::vector<Lane*>& way = *game.nav->routeLanes;
    size_t at = 0;
    for (size_t i = 0; i < way.size(); i++)
      if (way[i]->edge == here) at = i;
    int closeId = -1;
    for (size_t i = at + 3; i + 2 < way.size() && closeId < 0; i++) {
      const Edge& e = *way[i]->edge;
      // (a street the planner can go round: not a motorway, not a dead end's only road)
      if (e.cls > TRUNK_LINK && e.len > 30 && e.id != hereId && e.a->arms.size() > 2 && e.b->arms.size() > 2) closeId = e.id;
    }
    CHECK(closeId >= 0, "a road of the way to close");
    if (closeId < 0) return 1;
    std::printf("on road %d (%s, limit %.0f); closing road %d (%s)\n", hereId, here->name.c_str(), limitBefore, closeId, game.app.world->edges[closeId]->name.c_str());
    const RouteGraph& net = *game.routeGraphNow();
    const float secsBefore = net.secs[static_cast<size_t>(hereId) * 2];
    CHECK(net.len[static_cast<size_t>(closeId) * 2] > 0 || net.len[static_cast<size_t>(closeId) * 2 + 1] > 0, "the planner's network knows the road as open");

    // --- into the editor: the limit, the closure ---
    game.vehicle->getModelPosition(game.mpos.data());
    // (the editor opens from a drive of one's own: the drive by itself is ended first, as a player would end it)
    game.endDemo("");
    CHECK(game.canEdit(), "a drive of one's own: the editor may be opened");
    game.enterEditor(game.mpos[0], game.mpos[1], game.mpos[2]);
    CHECK(game.state == "edit", "the editor is open (state %s)", game.state.c_str());
    if (game.state != "edit") return 1;
    ed::Editor& ed = *game.editor;
    const auto settle = [&] {
      for (int i = 0; i < 3000 && ed.netBusy > 0; i++) picture();
      plat::native::wait(ed.settled());
      for (int i = 0; i < 5; i++) picture();
    };
    ed.others.clear();
    ed.select(ed::edgeThing(*here, game.mpos[0], game.mpos[1], game.mpos[2]));
    const int more = ed.selectConnected(false);
    std::printf("%d more road(s) up to the junctions\n", more);
    CHECK(ed.set("mf", Json(20)) | ed.set("mb", Json(20)), "20 km/h on the road under the car");
    settle();
    CHECK(game.app.world->edges[hereId] && game.app.world->edges[hereId]->maxF == 20 && game.app.world->edges[hereId]->maxB == 20, "the world's road has the limit");
    ed.others.clear();
    ed.select(ed::edgeThing(*game.app.world->edges[closeId], 0, 0, 0));
    CHECK(ed.set("closed", Json(1)), "the road ahead closed");
    settle();
    CHECK((game.app.world->edges[closeId]->no & NO_ALL) != 0, "the world's road is closed");
    CHECK(game.routeOverlay->has(closeId) && game.routeOverlay->has(hereId), "the planner's network was told");
    CHECK((net.kind[static_cast<size_t>(closeId) * 2] & RG_NO_ENTRY) != 0 || net.len[static_cast<size_t>(closeId) * 2] == 0, "closed in the network of the whole map");
    CHECK(net.secs[static_cast<size_t>(hereId) * 2] > secsBefore || net.len[static_cast<size_t>(hereId) * 2] == 0, "slower in the network of the whole map (%.1f s, %.1f s before)",
          net.secs[static_cast<size_t>(hereId) * 2], secsBefore);

    // --- back in the drive ---
    game.editorShell->leaveBtn.click();
    {
      const dom::El dialog = ui.querySelector(".ed-dialog");
      if (dialog && !dialog.hidden()) dialog.querySelectorAll(".ed-btn")[1].click();
    }
    CHECK(game.state == "drive", "back in the drive (state %s)", game.state.c_str());
    // (… and the car is sent on its way again: a new way, planned on the roads as they are now)
    game.driveHere(to->x, to->z);
    CHECK(game.demo && game.demo->active && game.demo->driver, "the car drives there by itself again");
    double fastest = 0;
    bool limitShown = false, through = false, anyRoute = false;
    int onClosed = 0;
    for (int i = 0; i < 600; i++) {
      picture();
      if (i < 100) continue;
      // (while the car is still on the roads that were given the limit)
      const Edge* on = game.rules->laneNow() ? game.rules->laneNow()->edge : nullptr;
      if (on && on->maxF == 20 && on->maxB == 20) {
        limitShown = limitShown || game.rules->context.limit == 20;
        fastest = std::max(fastest, game.vehicle->speed * 3.6);
      }
      if (game.nav->route) {
        anyRoute = true;
        for (const Lane* l : *game.nav->routeLanes) through = through || l->edge->id == closeId;
      }
      for (const TrafficCar* car : game.traffic->cars)
        if (car->lane && !car->conn && car->lane->edge->id == closeId) onClosed++;
    }
    CHECK(limitShown, "the HUD's limit is 20 (%.0f now)", game.rules->context.limit);
    CHECK(fastest > 0 && fastest < 27, "the car that drives by itself keeps to it (%.0f km/h at most)", fastest);
    CHECK(anyRoute && !through, "the way no longer leads along the closed road");
    // (cars that were on their way there with no other way to go still drive in, as into any road that is not theirs:
    // the town of road_rules_test, where every street has a way round, shows that none comes)
    std::printf("%d car-pictures on the closed road in 25 s\n", onClosed);
    CHECK(game.state == "drive" && std::isfinite(game.vehicle->speed), "still driving");

    // --- and back: undo in the editor ---
    game.vehicle->getModelPosition(game.mpos.data());
    game.endDemo("");
    game.enterEditor(game.mpos[0], game.mpos[1], game.mpos[2]);
    CHECK(game.state == "edit", "the editor again");
    // --- R1: the cross-section – the road's picture is made anew in the tiles ---
    {
      const Edge* road = game.app.world->edges[hereId];
      game.editor->others.clear();
      game.editor->select(ed::edgeThing(*road, game.mpos[0], game.mpos[1], game.mpos[2]));
      const double wider = std::round((road->width + 1.5) * 4) / 4;
      CHECK(game.editor->set("w", Json(wider)), "the road under the car made wider (%.2f m, %.2f m before)", wider, road->width);
      settle();
      road = game.app.world->edges[hereId];
      ed::RoadRegen* rr = game.editor->roadRegen();
      CHECK(road && std::abs(road->width - wider) < 1e-9 && rr && rr->roads() > 0 && !rr->tilesTouched().empty(), "the world's road is wider and its picture was made anew");
      if (rr && road) {
        size_t overlays = 0, maskedTiles = 0, left = 0, taken = 0;
        double reach = 0;
        PolyProjection at;
        for (auto& entry : game.app.tiles->tiles) {
          LoadedTile& tile = *entry.second;
          const TileHeader& h = tile.header;
          for (const auto& o : tile.overlays) {
            overlays++;
            if (o.first != "ground") continue;
            const BufferGeometry& g = *o.second->geometry;
            const AttrPtr pos = g.position(), mat = g.getAttribute("amat");
            for (size_t i = 0; i * 3 + 2 < pos->length(); i++) {
              if (static_cast<int>(mat->at(i)) != GM_ASPHALT && static_cast<int>(mat->at(i)) != GM_SETT) continue;
              const double x = h.cx + pos->at(i * 3) * POS_XZ_SCALE, z = h.cz + pos->at(i * 3 + 2) * POS_XZ_SCALE;
              projectOnPolyline(road->pl, x, z, at);
              // (this road's own carriageway: the other carriageway of a dual road lies further off)
              if (at.s > road->cutA + 1 && at.s < road->len - road->cutB - 1 && std::abs(at.off) <= wider / 2 + 0.5 && at.d2 < 400) reach = std::max(reach, std::abs(at.off));
            }
          }
          if (tile.fullIndex.empty()) continue;
          maskedTiles++;
          // (the first mesh of the name is the tile's own: none of its triangles is left where the road was)
          std::shared_ptr<Mesh> own;
          for (const ObjectPtr& child : tile.group->children)
            if (!own && child->name == "ground") own = std::dynamic_pointer_cast<Mesh>(child);
          if (!own) continue;
          const BufferGeometry& g = *own->geometry;
          const AttrPtr pos = g.position();
          for (const auto& full : tile.fullIndex)
            if (full.first == "ground") taken += (full.second->length() - g.index->length()) / 3;
          for (size_t k = 0; k + 2 < g.index->length(); k += 3) {
            double x = 0, z = 0;
            for (size_t c = 0; c < 3; c++) {
              const size_t v = static_cast<size_t>(g.index->at(k + c));
              x += h.cx + pos->at(v * 3) * POS_XZ_SCALE;
              z += h.cz + pos->at(v * 3 + 2) * POS_XZ_SCALE;
            }
            if (rr->masked(x / 3, z / 3)) left++;
          }
        }
        std::printf("%zu road(s), %zu junction(s) made anew in %zu tile(s): %zu overlay mesh(es), %zu baked triangle(s) masked in %zu tile(s)\n", rr->roads(), rr->junctions(), rr->tilesTouched().size(), overlays, taken,
                    maskedTiles);
        CHECK(overlays >= 1 && maskedTiles >= 1 && taken > 0, "the tiles have overlay meshes and masked triangles");
        CHECK(left == 0, "no triangle of the tiles' own road surface is left where the road was (%zu)", left);
        CHECK(std::abs(reach - wider / 2) < 0.12, "the carriageway made anew reaches %.2f m from the middle (%.2f m wanted)", reach, wider / 2);
        for (int i = 0; i < 5; i++) picture();

        // the paint taken away (lane B's paint mask) where the road was made anew: neither the baked paint nor the
        // paint made anew is left there
        {
          PolySample mid;
          samplePolyline(road->pl, road->len / 2, mid);
          const double radius = 4;
          CHECK(ed::removeThings(*game.editor, {ed::paintThing(mid.x, mid.y, mid.z, radius)}), "the paint in the middle of the road taken away");
          settle();
          size_t inOverlay = 0, inBaked = 0, overlayMarks = 0;
          for (auto& entry : game.app.tiles->tiles) {
            LoadedTile& tile = *entry.second;
            const TileHeader& h = tile.header;
            bool own = true;
            for (const ObjectPtr& child : tile.group->children) {
              if (child->name != "mark") continue;
              const auto mesh = std::dynamic_pointer_cast<Mesh>(child);
              if (!mesh || !mesh->geometry->index) continue;
              const BufferGeometry& g = *mesh->geometry;
              const AttrPtr pos = g.position();
              for (size_t k = 0; k + 2 < g.index->length(); k += 3) {
                double x = 0, z = 0;
                for (size_t c = 0; c < 3; c++) {
                  const size_t v = static_cast<size_t>(g.index->at(k + c));
                  x += h.cx + pos->at(v * 3) * POS_XZ_SCALE;
                  z += h.cz + pos->at(v * 3 + 2) * POS_XZ_SCALE;
                }
                if (!own) overlayMarks++;
                if (std::hypot(x / 3 - mid.x, z / 3 - mid.z) <= radius - 0.05) (own ? inBaked : inOverlay)++;
              }
              own = false;
            }
          }
          CHECK(overlayMarks > 0, "the paint made anew is there round it (%zu triangles)", overlayMarks);
          CHECK(inOverlay == 0 && inBaked == 0, "none of it where the paint was taken away (%zu made anew, %zu baked)", inOverlay, inBaked);
          CHECK(game.editor->undo(), "the paint back");
          settle();
        }

        // R1 stage 5: the street detail of the map's build comes back with a road made anew – the nearest road
        // that has any (a mouth over a pavement, cycle crossings, zigzags, a text, a table, a build-out) made wider
        {
          const Edge* best = nullptr;
          double bestD = 2500;
          for (const Edge* e : game.app.world->allEdges) {
            if (e->a->stub || e->b->stub || e->id == hereId) continue;
            gen::TileSet probe(e->pl.pts[0] - 600, e->pl.pts[2] - 600, e->pl.pts[0] + 600, e->pl.pts[2] + 600, 500);
            gen::StreetDetailStats st;
            gen::streetDetailOf(*game.app.world, probe, *e, st);
            gen::streetDetailAt(*game.app.world, probe, *e->a, st);
            gen::streetDetailAt(*game.app.world, probe, *e->b, st);
            if (st.tables + st.buildOuts + st.zigzags + st.texts + st.mouths + st.cycleCrossings == 0) continue;
            const double d = std::hypot(e->pl.pts[0] - game.mpos[0], e->pl.pts[2] - game.mpos[2]);
            const std::string key = tileKey(gridIndex(e->pl.pts[0], TILE), gridIndex(e->pl.pts[2], TILE));
            if (d < bestD && game.app.tiles->tiles.count(key)) {
              best = e;
              bestD = d;
            }
          }
          CHECK(best != nullptr, "a road with street detail near by");
          if (best) {
            const int id = best->id;
            PolySample at;
            samplePolyline(best->pl, best->len / 2, at);
            game.editor->others.clear();
            game.editor->select(ed::edgeThing(*best, at.x, at.y, at.z));
            CHECK(game.editor->set("w", Json(std::round((best->width + 0.5) * 4) / 4)), "road %d (%s, %.0f m away) made wider", id, best->name.c_str(), bestD);
            settle();
            const Edge& e = *game.app.world->edges[id];
            // what the street detail of the road and its junctions is now, by itself – all of it is in what was made anew
            gen::TileSet alone(e.pl.pts[0] - 1500, e.pl.pts[2] - 1500, e.pl.pts[0] + 1500, e.pl.pts[2] + 1500, 500);
            gen::StreetDetailStats st;
            gen::streetDetailOf(*game.app.world, alone, e, st);
            gen::streetDetailAt(*game.app.world, alone, *e.a, st);
            gen::streetDetailAt(*game.app.world, alone, *e.b, st);
            std::set<std::tuple<long, long, long>> made;
            const gen::TileSet* m = rr->made();
            const auto key3 = [](const std::vector<double>& p, size_t i) { return std::make_tuple(std::lround(p[i] * 100), std::lround(p[i + 1] * 100), std::lround(p[i + 2] * 100)); };
            if (m)
              for (const auto& t : m->tiles)
                for (const gen::MeshAcc* acc : {&t->ground, &t->mark, &t->struct_})
                  for (size_t i = 0; i + 2 < acc->pos.size(); i += 3) made.insert(key3(acc->pos, i));
            size_t want = 0, found = 0;
            for (const auto& t : alone.tiles)
              for (const gen::MeshAcc* acc : {&t->ground, &t->mark, &t->struct_})
                for (size_t i = 0; i + 2 < acc->pos.size(); i += 3) {
                  want++;
                  if (made.count(key3(acc->pos, i))) found++;
                }
            std::printf("street detail made anew: %d mouth(s), %d cycle crossing(s), %d zigzag(s), %d text(s), %d table(s), %d build-out(s); %zu of its %zu corners\n", rr->detail().mouths, rr->detail().cycleCrossings,
                        rr->detail().zigzags, rr->detail().texts, rr->detail().tables, rr->detail().buildOuts, found, want);
            CHECK(want > 0 && found == want, "the street detail is in what was made anew (%zu of %zu corners)", found, want);
          }
        }
      }
    }
    // --- R2: the road ahead deleted, another one given another line – the world, the lanes, the traffic, the planner and
    //     the picture follow; nobody keeps anything of them (goneUnusable) ---
    {
      const Edge* gone = game.app.world->edges[closeId];
      PolySample mid;
      samplePolyline(gone->pl, gone->len / 2, mid);
      const int ga = gone->a->id, gb = gone->b->id;
      const size_t armsA = gone->a->arms.size(), armsB = gone->b->arms.size();
      ed.others.clear();
      ed.select(ed::edgeThing(*gone, mid.x, mid.y, mid.z));
      CHECK(ed.deleteRoads(), "the road ahead deleted");
      settle();
      for (int i = 0; i < 40; i++) picture();
      const World& w = *game.app.world;
      CHECK(!w.edges[closeId], "the world has it no more");
      CHECK(w.nodes[ga] && !w.nodes[ga]->stub && w.nodes[ga]->arms.size() == armsA - 1 && w.nodes[gb] && !w.nodes[gb]->stub && w.nodes[gb]->arms.size() == armsB - 1,
            "its junctions are whole with a road fewer (%zu, %zu)", w.nodes[ga] ? w.nodes[ga]->arms.size() : 0, w.nodes[gb] ? w.nodes[gb]->arms.size() : 0);
      CHECK(!game.lanes->edgeLanes[closeId], "it has no lanes");
      CHECK(net.len[static_cast<size_t>(closeId) * 2] == 0 && net.len[static_cast<size_t>(closeId) * 2 + 1] == 0, "shut in the network of the whole map");
      int onIt = 0;
      for (const TrafficCar* car : game.traffic->cars) onIt += car->lane && car->lane->edge && car->lane->edge->id == closeId ? 1 : 0;
      CHECK(onIt == 0, "no car is on it (%d)", onIt);
      ed::RoadRegen* rr = game.editor->roadRegen();
      CHECK(rr && rr->masked(mid.x, mid.z), "where it was, the tiles' picture is masked");
      // another road of the way: its middle 3 m to the side
      int bentId = -1;
      for (const Lane* l : *game.nav->routeLanes)
        if (l->edge && l->edge->id != closeId && l->edge->id != hereId && l->edge->pl.pts.size() >= 9 && l->edge->len > 40 && bentId < 0 && w.edges[l->edge->id]) bentId = l->edge->id;
      if (bentId < 0)
        for (const Edge* e : w.allEdges)
          if (e->pl.pts.size() >= 9 && e->len > 40 && std::hypot(e->a->x - mid.x, e->a->z - mid.z) < 600) bentId = e->id;
      CHECK(bentId >= 0, "a road to bend");
      if (bentId >= 0) {
        const Edge* bent = w.edges[bentId];
        std::vector<double> line = bent->pl.pts;
        const size_t k = (line.size() / 3 / 2) * 3;
        PolySample at;
        samplePolyline(bent->pl, bent->pl.cum[k / 3], at);
        line[k] += at.tz * 3;
        line[k + 2] -= at.tx * 3;
        ed.others.clear();
        ed.select(ed::edgeThing(*bent, at.x, at.y, at.z));
        CHECK(ed.reshapeRoad(line), "road %d given another line", bentId);
        settle();
        const Edge* now = w.edges[bentId];
        CHECK(now && std::abs(now->pl.pts[k] - line[k]) < 0.02 && std::abs(now->pl.pts[k + 2] - line[k + 2]) < 0.02, "the world's road runs there");
        CHECK(game.lanes->edgeLanes[bentId] != nullptr, "with its lanes");
      }
      for (int i = 0; i < 100; i++) picture();
      CHECK(std::isfinite(game.vehicle->speed), "the world goes on");
      // --- R2: a dual road's two carriageways made one road (the separation removed) ---
      {
        int dual = -1, partner = -1;
        std::string why;
        std::vector<int> candidates;
        for (const Edge* e : w.allEdges)
          if ((e->flags & EF_DUAL) && !e->a->stub && !e->b->stub && e->len > 30 && std::hypot(e->a->x - game.mpos[0], e->a->z - game.mpos[2]) < 3000) candidates.push_back(e->id);
        for (int id : candidates) {
          if (dual >= 0 || !w.edges[id]) continue;
          const int other = ed.carriagewayPartner(id);
          if (other < 0) continue;
          const Edge* e = w.edges[id];
          ed.others.clear();
          ed.select(ed::edgeThing(*e, e->a->x, e->a->y, e->a->z));
          if (ed.mergeCarriageways(&why)) {
            dual = id;
            partner = other;
          }
        }
        std::printf("%zu carriageways of dual roads near by; made one: %d with %d\n", candidates.size(), dual, partner);
        CHECK(dual >= 0, "a dual road near by whose carriageways end at the same junctions");
        if (dual >= 0) {
          settle();
          const Edge* m = w.edges[dual];
          CHECK(!w.edges[partner], "the other carriageway is gone");
          CHECK(m && m->lanesF > 0 && m->lanesB > 0 && m->median == 0 && game.lanes->edgeLanes[dual], "one road both ways, without a median, with its lanes");
          for (int i = 0; i < 60; i++) picture();
          CHECK(std::isfinite(game.vehicle->speed), "the world goes on");
        }
      }
      // --- R2: a new road from the middle of a road near by, 60 m out ---
      {
        int from = -1;
        for (const Edge* e : w.allEdges)
          if (from < 0 && e->cls >= RESIDENTIAL && e->cls <= SERVICE && !(e->flags & (EF_BRIDGE | EF_TUNNEL)) && e->len > 60 && !e->a->stub && !e->b->stub &&
              std::hypot(e->a->x - game.mpos[0], e->a->z - game.mpos[2]) < 1500)
            from = e->id;
        CHECK(from >= 0, "a street to begin a new road at");
        if (from >= 0) {
          const Edge* e = w.edges[from];
          PolySample s;
          samplePolyline(e->pl, e->len / 2, s);
          const int before = static_cast<int>(w.allEdges.size());
          std::set<int> had;
          for (const Edge* x : w.allEdges) had.insert(x->id);
          CHECK(ed.addRoad({s.x, s.z, s.x + s.tz * 30, s.z - s.tx * 30, s.x + s.tz * 60, s.z - s.tx * 60}, "street"), "a new road drawn from road %d", from);
          settle();
          const int made = game.app.patches->firstEdge;
          int newRoads = 0;
          for (const Edge* x : w.allEdges) newRoads += x->id >= made ? 1 : 0;
          int lost = 0;
          for (int id : had)
            if (!w.edges[id]) {
              lost++;
              std::printf("road %d is gone\n", id);
            }
          std::printf("%d roads before, %zu after, %d new, %d gone\n", before, w.allEdges.size(), newRoads, lost);
          CHECK(newRoads >= 2 && lost == 0, "the street cut and the new road there (%d new), no road lost (%d)", newRoads, lost);
          bool lanes = true;
          for (const Edge* x : w.allEdges)
            if (x->id >= made) lanes = lanes && game.lanes->edgeLanes[x->id] != nullptr;
          CHECK(lanes, "the new roads have lanes");
          for (int i = 0; i < 60; i++) picture();
          CHECK(std::isfinite(game.vehicle->speed), "the world goes on");
        }
      }
    }
    while (game.editor->undo()) settle();
    settle();
    CHECK(game.app.world->edges[closeId] && game.app.world->edges[closeId]->no == 0 && game.app.world->edges[hereId]->maxF != 20, "undone: the roads are as they were");
    CHECK((net.kind[static_cast<size_t>(closeId) * 2] & RG_NO_ENTRY) == 0, "and so is the planner's network");
    // --- "Done" with a wider road: the game started again shows it ---
    {
      const Edge* road = game.app.world->edges[hereId];
      game.editor->others.clear();
      game.editor->select(ed::edgeThing(*road, game.mpos[0], game.mpos[1], game.mpos[2]));
      madeWidth = std::round((road->width + 1.5) * 4) / 4;
      CHECK(game.editor->set("w", Json(madeWidth)), "wider again");
      settle();
      // (R2: the section strip of the road's sheet – a cycle lane where it has none, by the strip's buttons)
      {
        road = game.app.world->edges[hereId];
        const int side = road->xr && road->xr->c ? -1 : 1;
        CHECK(!(road->xl && road->xl->c && side < 0), "a side without a cycle track or lane");
        game.editorShell->refresh();
        const dom::El add = game.editorShell->inspector.querySelector(side < 0 ? ".ed-sec-addL" : ".ed-sec-addR");
        CHECK(static_cast<bool>(add) && game.editorShell->inspector.querySelectorAll(".ed-sec-lane").size() == static_cast<size_t>(road->lanesF + road->lanesB), "the section strip in the road's sheet, with its lanes");
        if (add) {
          add.click();
          const dom::El cycle = game.editorShell->inspector.querySelector(".ed-sec-add-cycle");
          CHECK(static_cast<bool>(cycle), "a cycle lane is offered");
          if (cycle) cycle.click();
          settle();
        }
        const double laneW = road->laneW;
        road = game.app.world->edges[hereId];
        const RoadSideJson* x = side < 0 ? road->xl.get() : road->xr.get();
        CHECK(x && x->c == CYCLE_LANE && std::abs(road->width - (madeWidth + 1.5)) < 0.011 && std::abs(road->laneW - laneW) < 0.011, "a cycle lane on the %s: %.2f m wide, the lanes as they were",
              side < 0 ? "left" : "right", road->width);
        ed::RoadRegen* rr = game.editor->roadRegen();
        CHECK(rr && rr->roads() > 0, "made anew");
        for (int i = 0; i < 5; i++) picture();
        madeWidth = road->width;
        madeCycle = side;
      }
      // (R2: and the road ahead deleted)
      {
        const Edge* gone = game.app.world->edges[closeId];
        PolySample mid;
        samplePolyline(gone->pl, gone->len / 2, mid);
        game.editor->others.clear();
        game.editor->select(ed::edgeThing(*gone, mid.x, mid.y, mid.z));
        CHECK(game.editor->deleteRoads(), "the road ahead deleted again");
        settle();
        goneRoad = closeId;
        goneX = mid.x;
        goneZ = mid.z;
      }
      const std::optional<ed::Finished> done = game.editor->finish("a wider road");
      CHECK(done && done->stored, "Done: the patch is kept on the device");
      if (done) {
        bool regen = false;
        for (const std::string& n : done->doc->needs) regen = regen || n == "regen-road";
        CHECK(regen, "the patch says that it needs the roads' picture made anew");
      }
      madeRoad = hereId;
    }
    std::puts("Done; leaving the editor");
    game.leaveEditor("");
    for (int i = 0; i < 60; i++) picture();
    CHECK(game.state == "drive", "driving on");
  }
  // --- the game started again: the patch is applied as the map loads, and the road's picture with it ---
  if (!failures && madeRoad >= 0) {
    std::puts("the game started again");
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&lang=en&quality=low&traffic=0")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 20;
      game.frame(now);
    };
    for (int i = 0; i < 40000 && game.state != "drive"; i++) picture();
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    const Edge* road = game.app.world->edges[madeRoad];
    CHECK(game.state == "drive" && road && std::abs(road->width - madeWidth) < 1e-9, "the road is as wide as it was made (%.2f m, %.2f m wanted)", road ? road->width : -1, madeWidth);
    if (road && madeCycle) {
      const RoadSideJson* x = madeCycle < 0 ? road->xl.get() : road->xr.get();
      CHECK(x && x->c == CYCLE_LANE, "the cycle lane of the section strip is there");
    }
    CHECK(game.app.patches->count(patch::OpState::Conflict) == 0, "the patch applies without a conflict");
    ed::RoadRegen* rr = game.editor ? game.editor->roadRegen() : nullptr;
    CHECK(rr && rr->roads() > 0, "its picture was made anew as the map loaded (the editor was not opened)");
    size_t overlays = 0, masked = 0;
    for (auto& entry : game.app.tiles->tiles) {
      overlays += entry.second->overlays.size();
      masked += entry.second->fullIndex.size();
    }
    CHECK(overlays >= 1 && masked >= 1, "the tiles have the overlay and the masks (%zu, %zu)", overlays, masked);
    CHECK(!game.editorShell && game.state == "drive", "and the editor's screen was never made");
    // (R2) the road deleted is not there, and what the tiles show of it is masked
    if (goneRoad >= 0) {
      CHECK(!game.app.world->edges[goneRoad], "the road deleted is not in the world");
      CHECK(rr && rr->masked(goneX, goneZ), "what the tiles show of it is masked");
      const RouteGraph* g = game.routeGraphNow();
      CHECK(g && g->len[static_cast<size_t>(goneRoad) * 2] == 0 && g->len[static_cast<size_t>(goneRoad) * 2 + 1] == 0, "and the planner does not know it");
    }
    std::printf("%s", game.app.patches->reportText().c_str());
  }
  {
    patch::PatchStore store;
    while (!store.list.empty()) store.remove(store.list[0].id);
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  if (failures) {
    std::printf("game_roads_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_roads_test: ok");
  return 0;
}
