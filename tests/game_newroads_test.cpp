// SPDX-License-Identifier: AGPL-3.0-only
/**
 * New roads, a motorway, a bridge and a tunnel in the game, on the real map (docs/EDITOR.md 7.3 N1, N2; 2.4, lane x):
 *
 *  - in the editor, a motorway is drawn across a street near the car (the nearest with room beyond it) (it passes over it on a bridge with its
 *    headroom – two carriageways, the street not cut), a slip road from the street onto the carriageway that leads
 *    away from it (a merge; its signs: 330.1 where it leaves the street), a stretch of that carriageway after the
 *    merge made a bridge and its deck raised 3 m, a stretch after that made a tunnel and lowered 7 m under the ground
 *    (a tube, its portals, the terrain opened where the ground over it is thin);
 *  - a slip road leaves the motorway at its far end onto the road there (the motorway leads somewhere: one can drive
 *    there and on);
 *  - the planner's network has the new roads (their ways can be driven, the turns lead from the slip road onto the
 *    carriageway);
 *  - back in the drive, the car drives by itself to a place on the motorway after the tunnel: from the street onto the slip road, over
 *    the merge onto the motorway, over the bridge (above the ground) and through the tunnel (below it) – and the
 *    traffic drives the new roads too.
 *
 * It needs every layer of the game (no "LINK" line) and a graphics context.  The map:
 * /home/user/driving-simulator/public/map – without it, nothing to test.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/newroad.h"
#include "editor/tools/roadregen.h"
#include "game/game.h"
#include "game/nav.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/rules.h"
#include "sim/traffic.h"
#include "sim/vehicle/index.h"
#include "ui/editor/shell.h"
#include "world/routegraph.h"
#include "world/routeoverlay.h"
#include "worldgen/tunnel.h"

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

/** the next road of a one-way chain of carriageway after `e` (at its end b): the one that leaves there, of the motorway's class */
const Edge* nextCarriageway(const Edge& e) {
  if (!e.b) return nullptr;
  for (const Arm* a : e.b->arms)
    if (a->edge != &e && a->out && a->edge->cls == MOTORWAY && a->isExit) return a->edge;
  return nullptr;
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
  if (!plat::gl::createContext("game_newroads_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::native::savedFiles.clear();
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
    for (int i = 0; i < 100; i++) picture();
    World& w = *game.app.world;

    // --- a street near the car: two-way, of some standing, straight for 150 m – and room beyond it for a motorway ---
    // (the motorway's way: across the street – of the ways within 40° of square to it, the one that runs furthest
    // beyond it before it meets another road of the loaded map.  After the bridge over the street (its ramps ~150 m)
    // the test needs 420 m of carriageway on the ground – a slip road joins it, a bridge and a tunnel are made of it –
    // so the nearest street with 700 m of room that way is taken – and a road at its end, where a slip road leaves
    // the motorway again (a motorway that ends nowhere is no way one can drive around on: Drive there does not go
    // there); where none has, the one with the most room.)
    game.vehicle->getModelPosition(game.mpos.data());
    const double x0 = game.mpos[0], z0 = game.mpos[2];
    std::vector<std::pair<double, const Edge*>> streets;
    w.edgesInBox(x0 - 1200, z0 - 1200, x0 + 1200, z0 + 1200, [&](Edge& e) {
      if (e.tier < 2 || e.cls <= TRUNK_LINK || e.lanesF < 1 || e.lanesB < 1 || e.len < 150 || (e.flags & (EF_BRIDGE | EF_TUNNEL | EF_LINK | EF_MINOR_SERVICE | EF_ROUNDABOUT)) || e.access != ACCESS_YES || e.layer != 0) return;
      if (!e.a || !e.b || e.a->stub || e.b->stub) return;
      const double chord = std::hypot(e.b->x - e.a->x, e.b->z - e.a->z);
      if (chord < 0.95 * e.len) return;
      PolyProjection p;
      projectOnPolyline(e.pl, x0, z0, p);
      const double d = std::sqrt(p.d2);
      if (d < 1200) streets.emplace_back(d, &e);
    });
    std::sort(streets.begin(), streets.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    CHECK(!streets.empty(), "a straight street near the car");
    if (streets.empty()) return 1;
    const Edge* street = nullptr;
    double best = 0, free = -1, vx = 0, vz = 0;
    bool room = false;
    PolySample mid;
    for (const auto& [dist, cand] : streets) {
      PolySample m;
      samplePolyline(cand->pl, cand->len / 2, m);
      const double tx = m.tx, tz = m.tz;
      double cfree = -1, cvx = tz, cvz = -tx;
      bool cok = false;
      for (const int side : {1, -1})
        for (const double deg : {0.0, -20.0, 20.0, -40.0, 40.0}) {
          const double a = deg * M_PI / 180;
          const double cx = side * (tz * std::cos(a) - tx * std::sin(a)), cz = side * (-tx * std::cos(a) - tz * std::sin(a));
          double first = 1500;
          bool ok = false;  // (the road it meets: one can drive it both ways – a slip road leaves the motorway onto it)
          const double ax = m.x + cx * 30, az = m.z + cz * 30, bx = m.x + cx * 1500, bz = m.z + cz * 1500;
          w.segmentsInBox(std::min(ax, bx), std::min(az, bz), std::max(ax, bx), std::max(az, bz), [&](Edge& e, int k) {
            if (&e == cand || static_cast<size_t>(k) * 3 + 5 >= e.pl.pts.size()) return;
            const double* q = &e.pl.pts[static_cast<size_t>(k) * 3];
            const double rx = bx - ax, rz = bz - az, sx = q[3] - q[0], sz = q[5] - q[2];
            const double den = rx * sz - rz * sx;
            if (std::abs(den) < 1e-9) return;
            const double t = ((q[0] - ax) * sz - (q[2] - az) * sx) / den, u = ((q[0] - ax) * rz - (q[2] - az) * rx) / den;
            if (t >= 0 && t <= 1 && u >= 0 && u <= 1 && 30 + t * 1470 < first) {
              first = 30 + t * 1470;
              ok = e.layer == 0 && e.lanesF >= 1 && e.lanesB >= 1 && e.access == ACCESS_YES;
            }
          });
          const bool better = (ok && first >= 700) != (cok && cfree >= 700) ? ok && first >= 700 : first > cfree;
          if (better) {
            cfree = first;
            cok = ok;
            cvx = cx;
            cvz = cz;
          }
        }
      const bool fits = cok && cfree >= 700 && cfree < 1500, had = room;
      if (!had && (fits || cfree > free)) {
        street = cand;
        room = fits;
        best = dist;
        free = cfree;
        vx = cvx;
        vz = cvz;
        mid = m;
      }
      if (room) break;
    }
    const int streetId = street->id;
    // (the street's course as the motorway sees it: to its right)
    const double tx = -vz, tz = vx;
    const double reach = std::min(1500.0, free - 25);
    std::printf("the motorway's way runs %.0f m beyond the street before it meets another road (one to leave it onto: %d; %zu streets looked at)\n", free, room, streets.size());
    std::printf("street %d (%s), %.0f m, %.0f m from the car; crossing at (%.1f, %.1f)\n", streetId, street->name.c_str(), street->len, best, mid.x, mid.z);

    // --- the editor: a motorway across it ---
    game.enterEditor(mid.x, mid.y, mid.z);  // (where the work is, as a player looks there)
    CHECK(game.state == "edit", "the editor is open (state %s)", game.state.c_str());
    if (game.state != "edit") return 1;
    ed::Editor& ed = *game.editor;
    const auto settle = [&] {
      for (int i = 0; i < 3000 && ed.netBusy > 0; i++) picture();
      plat::native::wait(ed.settled());
      for (int i = 0; i < 5; i++) picture();
    };
    const int firstEdge = game.app.patches->firstEdge;
    const int roadsBefore = static_cast<int>(w.allEdges.size());
    std::string why;
    ed.motorwayLanes = 2;
    CHECK(ed.addRoadWith({mid.x - vx * 400, mid.z - vz * 400, mid.x + vx * reach, mid.z + vz * reach}, "motorway", "over", &why), "a motorway drawn across the street (%s)", why.c_str());
    settle();
    CHECK(w.edges[streetId] && std::abs(w.edges[streetId]->len - street->len) < 0.01, "the street is not cut");
    // the carriageway that leads away from the street's left (driven along v) – its pieces in order
    const Edge* first = nullptr;
    int motorways = 0;
    for (const Edge* e : w.allEdges) {
      if (e->id < firstEdge || e->cls != MOTORWAY) continue;
      motorways++;
      const double dir = (e->b->x - e->a->x) * vx + (e->b->z - e->a->z) * vz;
      // (its first piece: nothing of the motorway before it)
      bool before = false;
      for (const Arm* a : e->a->arms) before = before || (a->edge != e && a->edge->cls == MOTORWAY);
      if (dir > 0 && !before) first = e;
    }
    std::printf("%d roads before, %zu after, %d pieces of motorway\n", roadsBefore, w.allEdges.size(), motorways);
    CHECK(first && motorways >= 4, "two carriageways in pieces (%d)", motorways);
    if (!first) return 1;
    std::vector<const Edge*> chain;
    for (const Edge* e = first; e && chain.size() < 50; e = nextCarriageway(*e)) chain.push_back(e);
    // the bridge over the street
    const Edge* overStreet = nullptr;
    for (const Edge* e : chain)
      if ((e->flags & EF_BRIDGE) && e->layer == 1) {
        for (const ed::Crossed& c : ed::crossingsAlong(w, *e)) {
          PolySample cp;
          samplePolyline(e->pl, c.along, cp);
          PolyProjection sp;
          projectOnPolyline(w.edges[streetId]->pl, cp.x, cp.z, sp);
          if (sp.d2 < 4) overStreet = e;
        }
      }
    CHECK(overStreet, "a bridge carries it over the street");
    if (overStreet) {
      const double room = ed.clearanceOf(*overStreet);
      std::printf("headroom over the street: %.2f m\n", room);
      CHECK(room >= 5.35, "with the build's headroom (%.2f m)", room);
    }
    // (the at-grade piece after the bridge, at least 450 m long: the slip road joins it, a bridge and a tunnel are made of it)
    const Edge* after = nullptr;
    bool passed = false;
    for (const Edge* e : chain) {
      if (e == overStreet) passed = true;
      else if (passed && !(e->flags & (EF_BRIDGE | EF_TUNNEL)) && e->len >= 420) {
        after = e;
        break;
      }
    }
    CHECK(after, "a stretch on the ground after the bridge, long enough");
    if (!after) return 1;
    // --- the slip road: from the street, 60 m from the crossing on the side the carriageway lies, onto it ---
    // (on the side of the street where the carriageway driven away from it lies: to the right of the motorway's way)
    double sSlip = std::min(street->len - 10, street->len / 2 + 60);
    PolySample from;
    samplePolyline(w.edges[streetId]->pl, sSlip, from);
    if ((from.x - mid.x) * tx + (from.z - mid.z) * tz < 0) {
      sSlip = std::max(10.0, street->len / 2 - 60);
      samplePolyline(w.edges[streetId]->pl, sSlip, from);
    }
    const double tf = (from.x - mid.x) * tx + (from.z - mid.z) * tz;
    PolySample join;
    samplePolyline(after->pl, 60, join);
    const double side = (join.x - mid.x) * tx + (join.z - mid.z) * tz;  // (how far to the street's course the carriageway lies)
    const double along = (join.x - mid.x) * vx + (join.z - mid.z) * vz;
    const auto at = [&](double t, double v) { return std::array<double, 2>{mid.x + tx * t + vx * v, mid.z + tz * t + vz * v}; };
    const std::array<double, 2> p1 = at(tf, along * 0.35), p2 = at(side + (side > 0 ? 14 : -14), along * 0.75);
    CHECK(ed.addRoadWith({from.x, from.z, p1[0], p1[1], p2[0], p2[1], join.x, join.z}, "ramp", "over", &why), "a slip road drawn (%s)", why.c_str());
    settle();
    const Edge* ramp = nullptr;
    for (const Edge* e : w.allEdges)
      if (e->id >= firstEdge && e->cls == MOTORWAY_LINK) ramp = e;
    CHECK(ramp, "the slip road is there");
    if (!ramp) return 1;
    const int rampId = ramp->id;
    // (it may pass over a road on its way: its last piece is the one that merges)
    const Edge* rampEnd = ramp;
    for (const Edge* e : w.allEdges)
      if (e->id >= firstEdge && e->cls == MOTORWAY_LINK && e->b->arms.size() == 3) rampEnd = e;
    CHECK(rampEnd->b->ctrl == CTRL_MERGE, "it merges onto the motorway (%d)", rampEnd->b->ctrl);
    const Edge* onto = nullptr;
    for (const Arm* a : rampEnd->b->arms)
      if (a->isExit && a->edge != rampEnd) onto = a->edge;
    CHECK(onto && onto->cls == MOTORWAY, "onto a carriageway");
    {
      const ed::Step& last = ed.session.steps[ed.session.cursor - 1];
      bool sign = false;
      for (const patch::Op& o : last.ops)
        if (o.op == "add" && o.k == "sign" && o.v.at("s").isArray())
          for (const Json& c : o.v.at("s").array) sign = sign || c.asStr() == "330.1";
      CHECK(sign, "the motorway's sign where the slip road leaves the street");
    }
    if (!onto) return 1;
    // --- a bridge made of the carriageway after the merge, its deck 3 m up ---
    const int ontoId = onto->id;
    ed.others.clear();
    ed.select(ed::edgeThing(*onto, join.x, join.y, join.z));
    CHECK(ed.makeStructure("bridge", 40, 100, &why), "a bridge made of the carriageway (%s)", why.c_str());
    settle();
    const Edge* bridge = ed.selected && ed.selected->ref.n >= 0 ? w.edges[ed.selected->ref.n] : nullptr;
    CHECK(bridge && (bridge->flags & EF_BRIDGE), "the bridge is selected");
    if (!bridge) return 1;
    const int bridgeId = bridge->id;
    CHECK(ed.liftStructure(3), "its deck 3 m higher");
    settle();
    // --- a tunnel after it, 7 m under the ground ---
    const Edge* beyond = nextCarriageway(*w.edges[bridgeId]);
    CHECK(beyond && beyond->len > 240, "the carriageway after the bridge (%.0f m)", beyond ? beyond->len : 0.0);
    if (!beyond) return 1;
    PolySample tp;
    samplePolyline(beyond->pl, 120, tp);
    ed.others.clear();
    ed.select(ed::edgeThing(*beyond, tp.x, tp.y, tp.z));
    CHECK(ed.makeStructure("tunnel", 100, 220, &why), "a tunnel made of it (%s)", why.c_str());
    settle();
    const Edge* tunnel = ed.selected && ed.selected->ref.n >= 0 ? w.edges[ed.selected->ref.n] : nullptr;
    CHECK(tunnel && (tunnel->flags & EF_TUNNEL) && tunnel->layer == -1, "the tunnel is selected");
    if (!tunnel) return 1;
    const int tunnelId = tunnel->id;
    CHECK(ed.liftStructure(-7), "7 m deeper");
    settle();
    tunnel = w.edges[tunnelId];
    bridge = w.edges[bridgeId];
    ed::RoadRegen* rr = ed.roadRegen();
    CHECK(rr && rr->openRoads().count(tunnelId) && rr->tunnels().tunnels >= 1, "its tube made (%d tubes, %d portals)", rr ? rr->tunnels().tunnels : 0, rr ? rr->tunnels().portals : 0);
    {
      size_t opened = 0;
      for (auto& entry : game.app.tiles->tiles)
        for (const auto& f : entry.second->fullIndex) opened += f.first.rfind("terrain", 0) == 0 ? 1 : 0;
      CHECK(opened > 0, "the terrain opened over it (%zu levels of tiles)", opened);
    }
    if (tunnel && bridge) {
      PolySample tm, bm;
      samplePolyline(tunnel->pl, tunnel->len / 2, tm);
      samplePolyline(bridge->pl, bridge->len / 2, bm);
      const double gt = game.app.tiles->heightAt(tm.x, tm.z), gb = game.app.tiles->heightAt(bm.x, bm.z);
      std::printf("tunnel's road %.1f m under the ground, bridge's deck %.1f m over it\n", gt - tm.y, bm.y - gb);
      CHECK(gt - tm.y > 5, "the tunnel's road lies under the ground (%.1f m)", gt - tm.y);
      CHECK(bm.y - gb > 2, "the bridge's deck stands over it (%.1f m)", bm.y - gb);
    }
    // --- the planner's network has them ---
    const RouteGraph& net = *game.routeGraphNow();
    for (const int id : {rampId, ontoId, bridgeId, tunnelId}) {
      const size_t way = static_cast<size_t>(id) * 2;
      CHECK(way < static_cast<size_t>(net.n) && net.len[way] > 0, "road %d can be driven in the planner's network", id);
    }
    // --- a slip road off the carriageway's far end, straight on to the road the motorway stops short of ---
    const Edge* last = w.edges[tunnelId];
    for (const Edge* e = last; e; e = nextCarriageway(*e)) last = e;
    {
      const double ax = last->b->x, az = last->b->z, bx = ax + vx * 150, bz = az + vz * 150;
      double hit = 2, hx = 0, hz = 0;
      w.segmentsInBox(std::min(ax, bx), std::min(az, bz), std::max(ax, bx), std::max(az, bz), [&](Edge& e, int k) {
        // (a road one can drive both ways, on the ground)
        if (e.id >= firstEdge || e.layer != 0 || e.lanesF < 1 || e.lanesB < 1 || e.access != ACCESS_YES || static_cast<size_t>(k) * 3 + 5 >= e.pl.pts.size()) return;
        const double* q = &e.pl.pts[static_cast<size_t>(k) * 3];
        const double rx = bx - ax, rz = bz - az, sx = q[3] - q[0], sz = q[5] - q[2];
        const double den = rx * sz - rz * sx;
        if (std::abs(den) < 1e-9) return;
        const double t = ((q[0] - ax) * sz - (q[2] - az) * sx) / den, u = ((q[0] - ax) * rz - (q[2] - az) * rx) / den;
        if (t > 0 && t < hit && u >= 0 && u <= 1) {
          hit = t;
          hx = ax + rx * t;
          hz = az + rz * t;
        }
      });
      CHECK(hit <= 1, "a road ahead of the motorway's end");
      if (hit > 1) return 1;
      CHECK(ed.addRoadWith({ax, az, hx, hz}, "ramp", "join", &why), "a slip road off it drawn (%s)", why.c_str());
      settle();
      std::printf("the road ahead %.0f m from the motorway's end, at (%.1f, %.1f)\n", hit * 150, hx, hz);
      // (the slip road off: the one that begins at the carriageway's end)
      const Edge* off = nullptr;
      for (const Edge* e : w.allEdges)
        if (e->id >= firstEdge && e->cls == MOTORWAY_LINK && e->a && std::hypot(e->a->x - ax, e->a->z - az) < 3) off = e;
      if (off)
        std::printf("slip road off %d: %zu roads at its start, %zu at its end (%.1f m from the road ahead)\n", off->id, off->a->arms.size(), off->b ? off->b->arms.size() : 0,
                    off->b ? std::hypot(off->b->x - hx, off->b->z - hz) : -1.0);
      CHECK(off && off->a->arms.size() >= 2, "it leaves the motorway's end");
      CHECK(off && off->b && off->b->arms.size() >= 3, "… onto the road ahead (%zu roads at its end)", off && off->b ? off->b->arms.size() : 0);
      if (!off) return 1;
      last = nullptr;
      for (const Arm* a : off->a->arms)
        if (a->edge != off && a->edge->cls == MOTORWAY && a->isApproach) last = a->edge;
      CHECK(last, "the carriageway's last piece leads into it");
      if (!last) return 1;
    }
    // (the place to drive to: on the carriageway half way from the tunnel's end to the motorway's – well clear of the
    // road the slip road leads onto, so that only the carriageway is near it)
    PolySample goal;
    {
      std::vector<const Edge*> rest;
      for (const Edge* e = nextCarriageway(*w.edges[tunnelId]); e && rest.size() < 50; e = nextCarriageway(*e)) rest.push_back(e);
      double total = 0;
      for (const Edge* e : rest) total += e->len;
      double s = total / 2;
      for (const Edge* e : rest) {
        if (s <= e->len) {
          samplePolyline(e->pl, s, goal);
          break;
        }
        s -= e->len;
      }
      std::printf("%.0f m of carriageway after the tunnel; the place to drive to half way\n", total);
      CHECK(total > 100, "carriageway after the tunnel (%.0f m)", total);
    }
    {
      std::string made;
      for (const Edge* e : w.allEdges)
        if (e->id >= firstEdge) made += " " + std::to_string(e->id) + (e->cls == MOTORWAY ? "M" : e->cls == MOTORWAY_LINK ? "L" : "") + "(" + std::to_string(e->a->id) + ">" + std::to_string(e->b->id) + ")";
      std::printf("new roads:%s\n", made.c_str());
    }
    game.editorShell->leaveBtn.click();
    {
      const dom::El dialog = ui.querySelector(".ed-dialog");
      if (dialog && !dialog.hidden()) dialog.querySelectorAll(".ed-btn")[1].click();
    }
    CHECK(game.state == "drive", "back in the drive (state %s)", game.state.c_str());
    // (a drive to that place on the carriageway, as the big map's drive to a place does – startTrip with a spot on the
    // road and its direction; "Drive there" on the picture would choose a street beside a motorway: address.cpp's
    // findRoadSpot, "nobody lives on the motorway" – here the road the slip road leads onto)
    SpawnJson spot;
    spot.x = goal.x;
    spot.z = goal.z;
    spot.yaw = std::atan2(-goal.tx, -goal.tz);
    spot.kind = "street";
    game.startTrip({spot}, false, nullptr);
    CHECK(game.demo && game.demo->active && game.demo->driver, "the car drives there by itself");
    bool onRamp = false, onBridge = false, inTunnel = false, onMotorway = false, overGround = false, underGround = false, arrived = false;
    std::set<int> trafficOn;
<<<<<<< ours
=======
    bool watching = false, watched = false, spun = false;
>>>>>>> theirs
    for (int i = 0; i < 24000 && !arrived; i++) {
      picture();
      const Lane* l = game.rules->laneNow();
      const Edge* on = l ? l->edge : nullptr;
      game.vehicle->getModelPosition(game.mpos.data());
      if (on) {
        onRamp = onRamp || on->cls == MOTORWAY_LINK;
        onMotorway = onMotorway || (on->cls == MOTORWAY && on->id >= firstEdge);
        if (on->id == bridgeId) {
          onBridge = true;
          const double g = game.app.tiles->heightAt(game.mpos[0], game.mpos[2]);
          overGround = overGround || (g == g && game.mpos[1] > g + 2);
        }
        if (on->id == tunnelId) {
          inTunnel = true;
          const double g = game.app.tiles->heightAt(game.mpos[0], game.mpos[2]);
          underGround = underGround || (g == g && game.mpos[1] < g - 4);
        }
      }
<<<<<<< ours
=======
      // (2.6.x, maps lane – the flaky drive, lead's note: from the slip road to the tunnel's end the car's every
      // half second – where it is, on which road, how far off its middle, the ground, the cars near it)
      if (on && on->id >= firstEdge) watching = true;
      // (the cause of the flaky runs: a kink in the road between the bridge and the tunnel threw the car, which spun and
      // went on backwards – sometimes over the median onto the other carriageway.  It must stay on its wheels, forwards)
      if (watching && !arrived && game.vehicle->speed < -1) spun = true;
      if (watching && !watched && i % 40 == 0) {
        const double g = game.app.tiles->heightAt(game.mpos[0], game.mpos[2]);
        SurfaceHit sh = newSurfaceHit();
        const bool hitOk = w.surfaceAt(game.mpos[0], game.mpos[2], game.mpos[1] + 0.6, sh);
        std::printf("  [drive %5d] on %d%s lane %d; surface %d road %d off %.2f zone %d y %.2f; at (%.1f, %.2f, %.1f) ground %.2f, %.0f km/h", i, on ? on->id : -1,
                    on ? (on->flags & EF_TUNNEL ? " tunnel" : on->flags & EF_BRIDGE ? " bridge" : "") : "", l ? l->idx : -1, hitOk, sh.edge ? sh.edge->id : sh.node ? -2 : -1, sh.off,
                    sh.zone, sh.y, game.mpos[0], game.mpos[1], game.mpos[2], g, game.vehicle->speed * 3.6);
        for (const TrafficCar* car : game.traffic->cars) {
          const double d = std::hypot(car->x - game.mpos[0], car->z - game.mpos[2]);
          if (d < 35) std::printf("; car %.0f m on %d at %.0f km/h", d, car->lane ? car->lane->edge->id : -1, car->v * 3.6);
        }
        std::printf("\n");
        if (inTunnel && on && on->id != tunnelId) watched = true;
      }
>>>>>>> theirs
      if (i % 20 == 0)
        for (const TrafficCar* car : game.traffic->cars)
          if (car->lane && car->lane->edge->id >= firstEdge) trafficOn.insert(car->lane->edge->id);
      if (std::hypot(game.mpos[0] - goal.x, game.mpos[2] - goal.z) < 40 && on && on->cls == MOTORWAY && on->id >= firstEdge) arrived = true;
      if (i % 2000 == 200 && game.nav->route) {
        // (the way planned, road by road)
        std::string way;
        int prev = -1;
        for (const Lane* l : *game.nav->routeLanes)
          if (l->edge->id != prev) {
            prev = l->edge->id;
            way += " " + std::to_string(prev);
          }
        std::printf("       the way:%s\n", way.c_str());
        const int to = game.edgeNear(goal.x, goal.z);
        const std::optional<std::vector<int>> ways = l && to >= 0 ? quickestToEdge(*game.routeGraphNow(), wayOf(*l), to) : std::nullopt;
        std::string list;
        if (ways)
          for (const int v : *ways) list += " " + std::to_string(v >> 1) + (v & 1 ? "-" : "+");
        std::printf("       to road %d, planned:%s\n", to, ways ? list.c_str() : " none");
      }
      if (i % 2000 == 0)
        std::printf("%5d: on %d (%s), %.0f km/h, %.0f m to go\n", i, on ? on->id : -1, on ? on->name.c_str() : "", game.vehicle->speed * 3.6, std::hypot(game.mpos[0] - goal.x, game.mpos[2] - goal.z));
    }
    std::printf("slip road %d, motorway %d, bridge %d (over the ground %d), tunnel %d (under it %d), arrived %d; traffic on %zu new roads\n", onRamp, onMotorway, onBridge, overGround, inTunnel, underGround, arrived,
                trafficOn.size());
    CHECK(onRamp, "the car took the slip road");
    CHECK(onMotorway, "… onto the motorway");
    CHECK(onBridge && overGround, "… over the bridge, above the ground");
    CHECK(!spun, "… forwards all the way from the slip road (the car never spun round)");
    CHECK(inTunnel && underGround, "… through the tunnel, under the ground");
    CHECK(arrived, "… to the place on the motorway after the tunnel");
    CHECK(!trafficOn.empty(), "the traffic drives the new roads too (%zu)", trafficOn.size());
    CHECK(std::isfinite(game.vehicle->speed), "the world goes on");
  }
  if (failures) {
    std::printf("game_newroads_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_newroads_test: ok");
  return 0;
}
