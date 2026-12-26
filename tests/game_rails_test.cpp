// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Rails, stops and lines built in the editor and run in play, on the real map (docs/EDITOR.md 7.3 N3, N4 – 2.4,
 * lane t):
 *
 *  - in the editor, near the trams of line 5 in Baunatal: a new track branches off the line's track after one of its
 *    stops (the track is cut there: a switch, three pieces join) and runs over a street (a level crossing on it, the
 *    St Andrew's crosses before it) to beyond it; it is drawn (an overlay of the tiles); a second track is made beside
 *    it and taken away again (single ↔ double); a new stop is put beside it, with a shelter and a bench; a new line
 *    from the line's stop to the new one, every 5 minutes the whole day;
 *  - the game's trams, lines, stops and timetable are built anew from it: the network has the switch and the new
 *    piece, the street's level crossing is an installation of the crossings, the line runs over the switch onto the
 *    new track, the timetable has its trips;
 *  - back in the drive, a tram of the new line comes, runs over the switch and the level crossing and stands at the
 *    new stop – its timetable's; a stop taken out of the map's line 5 (without its stop) is no more called at by it;
 *  - (N6, rails) the patch baked into a part of the map (editor/bake.h – what tools/dev/fs_bake does), proven, and the
 *    game started anew from the map with the part and without the patch: the tracks, the stop and the line are the
 *    map's own now (nothing applied, nothing drawn anew), and a tram of the new line runs over the switch to the new
 *    stop.
 *
 * It needs every layer of the game (no "LINK" line) and a graphics context.  The map:
 * /home/user/driving-simulator/public/map – without it, nothing to test.
 */
#include <execinfo.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "editor/bake.h"
#include "editor/editor.h"
#include "editor/tools/rail.h"
#include "editor/tools/railpicture.h"
#include "game/game.h"
#include "game/railedit.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/levelcrossing.h"
#include "sim/rail.h"
#include "sim/timetable.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
#include "world/mapfiles.h"
#include "world/mappart.h"
#include "world/stops.h"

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

std::vector<double> cumOf(const std::vector<double>& p) {
  std::vector<double> c(p.size() / 3, 0);
  for (size_t i = 1; i < c.size(); i++) c[i] = c[i - 1] + std::hypot(p[i * 3] - p[i * 3 - 3], p[i * 3 + 2] - p[i * 3 - 1]);
  return c;
}

/** x, y, z and the direction at `s` along a piece */
std::array<double, 5> at(const std::vector<double>& p, double s) {
  const std::vector<double> c = cumOf(p);
  for (size_t i = 1; i < c.size(); i++)
    if (c[i] >= s || i + 1 == c.size()) {
      const double l = c[i] - c[i - 1];
      const double t = l > 0 ? std::clamp((s - c[i - 1]) / l, 0.0, 1.0) : 0;
      return {p[i * 3 - 3] + (p[i * 3] - p[i * 3 - 3]) * t, p[i * 3 - 2] + (p[i * 3 + 1] - p[i * 3 - 2]) * t, p[i * 3 - 1] + (p[i * 3 + 2] - p[i * 3 - 1]) * t, (p[i * 3] - p[i * 3 - 3]) / l,
              (p[i * 3 + 2] - p[i * 3 - 1]) / l};
    }
  return {p[0], p[1], p[2], 1, 0};
}

/** (a crash says where it happened: the frames, for addr2line) */
void onCrash(int sig) {
  void* frames[64];
  const int n = backtrace(frames, 64);
  std::fprintf(stderr, "signal %d – the frames:\n", sig);
  backtrace_symbols_fd(frames, n, 2);
  _exit(128 + sig);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::signal(SIGSEGV, onCrash);
  std::signal(SIGABRT, onCrash);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase(), "web/");
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_rails_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  setenv("FS_RAIL_TRACE", "1", 1);
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::native::savedFiles.clear();
  // (N6, rails: the patch made, and the tracks the map had – for the game started from the part)
  std::shared_ptr<const patch::PatchDoc> made;
  size_t piecesKnown = 0;
  {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    dom::native::setRect(ui, {0, 0, 800, 450});
    Game game(canvas, ui);
    // (in Baunatal, between the stops Waldmannstraße and Mattenberg Siedlung of the lines 2 and 5)
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&lang=en&quality=low&traffic=1&at=2470,-1860,0")));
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
    // (the tracks, the lines, their timetables and the stops are read while the drive begins)
    for (int i = 0; i < 40000 && !(game.rail && !game.rail->net.paths.empty() && game.lines && game.timetable && game.stops); i++) picture();
    CHECK(game.rail && game.lines && game.timetable && game.stops, "tracks, lines, timetables and stops are there");
    if (!game.rail || !game.lines || !game.timetable || !game.stops) return 1;
    for (int i = 0; i < 100; i++) picture();
    game.vehicle->getModelPosition(game.mpos.data());
    const double cx = game.mpos[0], cz = game.mpos[2];
    const size_t piecesBefore = game.rail->net.paths.size();
    piecesKnown = piecesBefore;
    std::printf("%zu pieces of track, %zu lines; the car at %.0f %.0f\n", piecesBefore, game.lines->lines.size(), cx, cz);

    // --- line 5 to Baunatal, and one of its stops near the car: the new track branches off after it ---
    int line5 = -1;
    for (size_t i = 0; i < game.lines->lines.size(); i++)
      if (game.lines->lines[i].ref == "5" && game.lines->lines[i].to.rfind("Baunatal", 0) == 0) line5 = static_cast<int>(i);
    CHECK(line5 >= 0, "line 5 to Baunatal");
    if (line5 < 0) return 1;
    game.enterEditor(game.mpos[0], game.mpos[1], game.mpos[2]);
    CHECK(game.state == "edit", "the editor is open (state %s)", game.state.c_str());
    if (game.state != "edit") return 1;
    for (int i = 0; i < 60; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::RailEditor* re = railEditor(game);
    CHECK(re != nullptr, "the editor's rails");
    if (!re) return 1;
    const patch::TransitResult& r0 = re->now();
    CHECK(r0.rails && r0.rails->size() == piecesBefore && !r0.edited, "the editor sees the map's tracks as they are");
    const std::vector<patch::LineCall> calls5 = r0.calls[static_cast<size_t>(line5)];
    // (the stop of the line nearest the car, not its last)
    int callA = -1;
    double best = 1e9;
    for (size_t k = 0; k + 1 < calls5.size(); k++) {
      const double d = std::hypot(calls5[k].x - cx, calls5[k].z - cz);
      if (d < best) {
        best = d;
        callA = static_cast<int>(k);
      }
    }
    CHECK(callA >= 0 && best < 600, "a stop of line 5 near the car: %.0f m", best);
    if (callA < 0) return 1;
    const patch::LineCall A = calls5[static_cast<size_t>(callA)];
    const LineJson& l5 = (*r0.lines).lines[static_cast<size_t>(line5)];
    // the piece the line runs after it, and the way it runs it
    const std::pair<int, double> stopA = l5.stops[static_cast<size_t>(callA)];
    int dirA = 1;
    for (const auto& [p, d] : l5.paths)
      if (p == stopA.first) dirA = d;
    const std::vector<double>& pa = (*r0.rails)[static_cast<size_t>(stopA.first)].p;
    const double lenA = cumOf(pa).back();
    // the switch: 40 m after the stop along the way the line runs (within the piece)
    const double sS = std::clamp(stopA.second + dirA * 40.0, 8.0, lenA - 8);
    const std::array<double, 5> S = at(pa, sS);
    const double tx = S[3] * dirA, tz = S[4] * dirA;
    std::printf("line 5's stop %s at %.0f %.0f; the switch on piece %d at %.0f m (%.0f %.0f), the way on %.2f %.2f\n", A.name.c_str(), A.x, A.z, stopA.first, sS, S[0], S[2], tx, tz);
    // the street to cross: a road on the level, ahead of the switch and to one side (15° … 55° off the track), 50 … 160 m away, not where the car is
    World& w = *game.app.world;
    const Edge* street = nullptr;
    std::array<double, 2> Q{};
    double qBest = 1e9;
    w.edgesInBox(S[0] - 200, S[2] - 200, S[0] + 200, S[2] + 200, [&](Edge& e) {
      if (e.lanesF + e.lanesB == 0 || (e.flags & (EF_BRIDGE | EF_TUNNEL)) || e.layer != 0 || e.len < 30) return;
      for (double s = 10; s < e.len - 10; s += 5) {
        PolySample ps;
        samplePolyline(e.pl, s, ps);
        const double dx = ps.x - S[0], dz = ps.z - S[2];
        const double d = std::hypot(dx, dz);
        if (d < 50 || d > 160) continue;
        const double cosA = (dx * tx + dz * tz) / d;
        if (cosA < std::cos(55 * M_PI / 180) || cosA > std::cos(15 * M_PI / 180)) continue;
        if (std::hypot(ps.x - cx, ps.z - cz) < 60) continue;
        // (a track already there: not this one)
        if (re->railNear(ps.x, ps.z, 12) >= 0) continue;
        const double score = std::abs(d - 90);
        if (score < qBest) {
          qBest = score;
          street = &e;
          Q = {ps.x, ps.z};
        }
      }
    });
    CHECK(street != nullptr, "a street to cross ahead of the switch");
    if (!street) return 1;
    const int streetId = street->id;
    const std::string streetName = street->name;
    const double qx = Q[0], qz = Q[1];
    const double ux = (qx - S[0]) / std::hypot(qx - S[0], qz - S[2]), uz = (qz - S[2]) / std::hypot(qx - S[0], qz - S[2]);
    const std::array<double, 2> E{qx + ux * 45, qz + uz * 45};
    std::printf("the street %d (%s) crossed at %.0f %.0f, the track ends at %.0f %.0f\n", streetId, streetName.c_str(), qx, qz, E[0], E[1]);
    const size_t xingsBefore = street->xings.size();
    const auto settle = [&] {
      Task<void> done = ed.settled();
      for (int i = 0; i < 200000 && !done.done(); i++) picture();
      plat::native::wait(std::move(done));
      for (int i = 0; i < 10; i++) picture();
    };

    // --- N3: the new track (a switch, a level crossing) ---
    std::string why;
    std::printf("the new track …\n");
    const bool added = re->addTrack({S[0], S[2], qx, qz, E[0], E[1]}, RAIL_TRAM, true, &why);
    std::printf("… made: %d\n", added ? 1 : 0);
    CHECK(added, "the new track (%s)", why.c_str());
    if (!added) return 1;
    settle();
    std::printf("settled\n");
    const patch::TransitResult& r1 = re->now();
    CHECK(r1.edited && r1.rails->size() == piecesBefore + 2, "a cut and a new piece: %zu pieces", r1.rails->size());
    CHECK(ed.selected && ed.selected->kind == "rail", "the new track is selected");
    const int branch = ed.selected ? patch::findRail(r1, ed.selected->ref) : -1;
    CHECK(branch >= 0, "the new track found by its ref");
    if (branch < 0) return 1;
    const std::vector<double> bp = (*r1.rails)[static_cast<size_t>(branch)].p;
    {
      // (the switch: where the new track begins, three pieces join)
      const RailJson& b = (*r1.rails)[static_cast<size_t>(branch)];
      CHECK(b.a.size() == 2, "three pieces join at the switch: %zu", b.a.size());
      CHECK(std::hypot(bp[0] - S[0], bp[2] - S[2]) < 0.5, "it begins on the line's track");
      // (it crosses the street: the rails' foot by the street's surface there)
      double near = 1e9;
      for (size_t i = 0; i + 2 < bp.size(); i += 3) near = std::min(near, std::hypot(bp[i] - qx, bp[i + 2] - qz));
      CHECK(near < 3, "it runs over the street: %.1f m", near);
    }
    // the game's tracks are built anew from it
    for (int i = 0; i < 20; i++) picture();
    CHECK(game.rail->net.paths.size() == piecesBefore + 2, "the game's network has the cut and the new piece: %zu", game.rail->net.paths.size());
    {
      // (a way from the line's stop over the switch onto the new track)
      const std::optional<patch::RailWay> way = patch::railWay(*r1.rails, stopA.first, stopA.second, dirA, branch, 60);
      CHECK(way && way->seq.back().first == branch, "a way from the line's stop onto the new track");
    }
    // the level crossing
    const Edge* st = w.edges[streetId];
    CHECK(st != nullptr, "the street is there");
    int tramXing = -1;
    if (st)
      for (size_t k = 0; k < st->xings.size(); k++)
        if (st->xings[k].k == XING_TRAM) tramXing = static_cast<int>(k);
    CHECK(st && st->xings.size() == xingsBefore + 1 && tramXing >= 0, "a level crossing of the trams on the street: %zu → %zu", xingsBefore, st ? st->xings.size() : 0);
    // the picture: drawn anew, in the tile of the crossing
    {
      RailEditState& state = railEdit(game);
      CHECK(state.picture != nullptr, "the tracks' picture");
      if (state.picture) {
        const std::vector<std::string> tiles = state.picture->tilesDrawn();
        CHECK(!tiles.empty(), "drawn into tiles");
        size_t tris = 0;
        for (const std::string& k : tiles) tris += state.picture->triangles(k);
        CHECK(tris > 200, "rails and their bed: %zu triangles", tris);
        bool overlay = false;
        for (const std::string& k : tiles)
          if (game.app.tiles->tiles.count(k))
            for (const auto& o : game.app.tiles->tiles.at(k)->overlays) overlay = overlay || o.first == "rails";
        CHECK(overlay, "in the loaded tiles' pictures");
      }
    }
    // single ↔ double: a second track beside it, and away again
    {
      std::string whyTwin;
      CHECK(re->secondTrack(branch, &whyTwin), "a second track (%s)", whyTwin.c_str());
      settle();
      const patch::TransitResult& r2 = re->now();
      const int b2 = patch::findRail(r2, patch::railRef(r1, branch));
      const int twin = b2 >= 0 ? re->twinOf(b2) : -1;
      CHECK(twin >= 0, "the double track");
      const std::vector<int> ways = patch::railWays(*r2.rails);
      CHECK(twin >= 0 && b2 >= 0 && ways[static_cast<size_t>(b2)] != 0 && ways[static_cast<size_t>(twin)] == -ways[static_cast<size_t>(b2)], "the two tracks run opposite ways");
      CHECK(b2 >= 0 && re->singleTrack(b2), "single track again");
      settle();
      CHECK(re->now().rails->size() == piecesBefore + 2 && re->twinOf(patch::findRail(re->now(), patch::railRef(r1, branch))) < 0, "the second track is gone");
    }

    // --- N4: a new stop beside the new track, beyond the street; a new line to it, every 5 minutes ---
    const std::array<double, 5> B = at(bp, std::max(10.0, cumOf(bp).back() - 15));
    const double bx = B[0] - B[4] * 3, bz = B[2] + B[3] * 3;
    CHECK(re->addStop(bx, bz, "Neue Haltestelle", STOP_FLAG_TRAM, STOP_FLAG_SHELTER | STOP_FLAG_BENCH | STOP_FLAG_LIT, &why), "the new stop (%s)", why.c_str());
    for (int i = 0; i < 20; i++) picture();
    const int placeB = re->stopNear(bx, bz, 2);
    CHECK(placeB >= 0 && ed.selected && ed.selected->kind == "stop", "the new stop is there and selected");
    CHECK(game.stops && game.stops->named("Neue Haltestelle", bx, bz) != nullptr, "the game's stops have it");
    std::printf("the stop's look …\n");
    CHECK(re->setLook(placeB, STOP_FLAG_BIN, true), "its look: a bin too");
    std::printf("… changed\n");
    const int placeA = re->stopNear(A.x, A.z, 40);
    CHECK(placeA >= 0, "the stop of line 5 as a stop place");
    std::printf("the line: from place %d to %d\n", placeA, placeB);
    patch::Headway allDay{0, 86400 - 600, 5};
    const bool lineMade = re->addLine({placeA, placeB}, "E1", "#0069b4", allDay, false, &why);
    CHECK(lineMade, "the new line (%s)", why.c_str());
    if (!lineMade) return 1;
    for (int i = 0; i < 20; i++) picture();
    const patch::TransitResult& r3 = re->now();
    const int lineE = static_cast<int>(r3.lines->lines.size()) - 1;
    // (copies: the editor's result is made anew by every step)
    const LineJson le = r3.lines->lines[static_cast<size_t>(lineE)];
    CHECK(le.ref == "E1" && le.stops.size() == 2 && std::find(r3.broken.begin(), r3.broken.end(), lineE) == r3.broken.end(), "the line is routed: %zu stops", le.stops.size());
    const int branchNow = patch::findRail(r3, patch::railRef(r1, branch));
    bool overBranch = false;
    for (const auto& [p, d] : le.paths) overBranch = overBranch || p == branchNow;
    CHECK(overBranch, "it runs over the new track");
    CHECK(game.lines && static_cast<int>(game.lines->lines.size()) == lineE + 1, "the game's lines have it");
    // (its timetable comes with the lines' – read on)
    for (int i = 0; i < 400 && !(game.timetable && game.timetable->tram(lineE)); i++) picture();
    const TimetableLine* tl = game.timetable ? game.timetable->tram(lineE) : nullptr;
    CHECK(tl && !tl->patterns.empty() && tl->patterns[0].starts[0].size() > 200, "its timetable: every 5 minutes the whole day");
    // a stop taken out of line 5 (without the stop itself): the line goes on without it
    const int calls5n = static_cast<int>(re->now().calls[static_cast<size_t>(line5)].size());
    const int dropK = callA > 0 ? callA - 1 : callA + 1;
    const std::string dropped = calls5[static_cast<size_t>(dropK)].name;
    CHECK(re->removeCall(line5, dropK, false), "a stop out of line 5");
    for (int i = 0; i < 20; i++) picture();
    CHECK(static_cast<int>(re->now().calls[static_cast<size_t>(line5)].size()) == calls5n - 1, "line 5 has one stop fewer");
    CHECK(re->stopNear(calls5[static_cast<size_t>(dropK)].x, calls5[static_cast<size_t>(dropK)].z, 60) >= 0, "the stop %s itself stays", dropped.c_str());
    CHECK(std::find(re->now().broken.begin(), re->now().broken.end(), line5) == re->now().broken.end(), "line 5 still has its way");

    // --- Done, back in the drive: a tram of the new line runs over the switch and the crossing to the new stop ---
    std::printf("Done …\n");
    const std::optional<ed::Finished> fin = ed.finish("Neue Strecke");
    std::printf("… finished\n");
    CHECK(fin && fin->doc, "the patch is made");
    if (fin && fin->doc) {
      int rails = 0, stopsN = 0, linesN = 0;
      for (const patch::Op& o : fin->doc->ops) {
        const std::string& k = !o.t.empty() ? o.t.k : o.k;
        rails += k == "rail";
        stopsN += k == "stop";
        linesN += k == "line";
      }
      CHECK(rails >= 2 && stopsN >= 1 && linesN >= 2, "its operations: %d on tracks, %d on stops, %d on lines", rails, stopsN, linesN);
      made = fin->doc;
    }
    game.leaveEditor("");
    std::printf("left the editor\n");
    for (int i = 0; i < 200 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "back in the drive");
    CHECK(game.rail->net.paths.size() == piecesBefore + 2, "the network as the patch has it");
    {
      // (the crossings follow the network: an installation of the street's level crossing)
      for (int i = 0; i < 100; i++) {
        std::printf("crossings, picture %d\n", i);
        picture();
      }
      const Edge* e = w.edges[streetId];
      const std::vector<LevelCrossing*>* on = e && game.levelCrossings ? game.levelCrossings->on(*e) : nullptr;
      CHECK(on && !on->empty(), "the level crossing is an installation of the crossings");
      if (on && !on->empty()) CHECK(!(*on)[0]->hits.empty(), "it knows the track that crosses it");
    }
    // (the new line as the game has it now – after Done, the patch kept)
    CHECK(game.lines && static_cast<int>(game.lines->lines.size()) > lineE && game.lines->lines[static_cast<size_t>(lineE)].stops.size() == 2, "the game has the new line after Done");
    if (!game.lines || static_cast<int>(game.lines->lines.size()) <= lineE || game.lines->lines[static_cast<size_t>(lineE)].stops.size() < 2) return 1;
    const LineJson ln = game.lines->lines[static_cast<size_t>(lineE)];
    const std::array<double, 5> markB = at(game.rail->net.paths[static_cast<size_t>(ln.stops[1].first)].pts, ln.stops[1].second);
    bool came = false, overSwitch = false, stood = false;
    double closest = 1e9;
    for (int i = 0; i < 20 * 60 * 12 && !stood; i++) {
      if (i < 3 || i % 2000 == 0) std::printf("drive, picture %d\n", i);
      picture();
      for (const auto& v : game.rail->vehicles) {
        if (!v->line || v->line->index != lineE) continue;
        came = true;
        if (v->path == ln.stops[1].first) overSwitch = true;
        RailSample smp;
        game.rail->net.sample(v->path, v->s, smp);
        const double d = std::hypot(smp.x - markB[0], smp.z - markB[2]);
        closest = std::min(closest, d);
        if (v->path == ln.stops[1].first && std::abs(v->s - ln.stops[1].second) < 4 && v->speed < 0.3) stood = true;
      }
    }
    CHECK(came, "a tram of the new line came");
    CHECK(overSwitch, "it ran over the switch onto the new track");
    CHECK(stood, "it stood at the new stop (closest %.0f m)", closest);
  }

  // --- (N6, rails) the patch baked into a part; the game started from the map with the part, without the patch ---
  if (made) {
    std::printf("the bake …\n");
    std::shared_ptr<MapFiles> files = diskFiles(mapDir);
    std::vector<std::shared_ptr<const patch::PatchDoc>> patches{made};
    ed::BakeOptions options;
    options.n = 1;
    const ed::BakeResult r = plat::native::wait(ed::bake(files, patches, options));
    CHECK(r.ok, "baked (%s)", r.error.c_str());
    for (const ed::BakeOp& o : r.left) std::printf("  left op %zu %s: %s\n", o.op, o.what.c_str(), o.why.c_str());
    for (const std::string& n : r.notes) std::printf("  note: %s\n", n.c_str());
    size_t transitLeft = 0;
    for (const ed::BakeOp& o : r.left) transitLeft += o.what.find(" rail") != std::string::npos || o.what.find(" stop") != std::string::npos || o.what.find(" line") != std::string::npos;
    CHECK(r.ok && transitLeft == 0, "the tracks, stops and lines baked (%zu left)", transitLeft);
    const auto holds = [&](const char* f) { return std::find(r.transitWritten.begin(), r.transitWritten.end(), f) != r.transitWritten.end(); };
    CHECK(holds("rails.json.gz") && holds("stops.json.gz") && holds("lines.json.gz") && holds("timetable.json.gz"), "the part holds the region's tracks, stops, lines and timetables");
    size_t shots = 0;
    const std::string diff = plat::native::wait(ed::proveBake(files, patches, r, &shots));
    CHECK(diff.empty() && shots > 0, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
    // the map folder as the admin publishes it: map.json with the part, the part beside it (the rest of the folder as it is)
    const std::filesystem::path out = std::filesystem::temp_directory_path() / "fs-game-rails-part";
    std::filesystem::remove_all(out);
    std::filesystem::create_directories(out / "parts");
    {
      std::shared_ptr<MapFiles> published = ed::filesWithPart(files, r);
      const std::optional<Bytes> index = plat::native::wait(published->bytes("map.json"));
      const Bytes tar = r.tar();
      std::FILE* f = std::fopen((out / "map.json").c_str(), "wb");
      if (f && index) std::fwrite(index->data(), 1, index->size(), f);
      if (f) std::fclose(f);
      std::FILE* t = std::fopen((out / "parts" / "1.tar").c_str(), "wb");
      if (t) std::fwrite(tar.data(), 1, tar.size(), t);
      if (t) std::fclose(t);
      std::printf("the part: %zu bytes, %zu tiles\n", tar.size(), r.entry.tiles.size());
    }
    plat::native::mount(plat::locationBase() + "map/map.json", (out / "map.json").string());
    plat::native::mount(plat::locationBase() + "map/parts/", (out / "parts").string() + "/");
    // (no patch of the player's: the part alone)
    plat::localStorage().removeItem(ed::SESSION_KEY);
    plat::localStorage().removeItem(patch::STORE_LIST_KEY);
    plat::native::savedFiles.clear();
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    dom::native::setRect(ui, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&lang=en&quality=low&traffic=1&at=2470,-1860,0")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 20;
      game.frame(now);
    };
    for (int i = 0; i < 40000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "the game with the part: state %s", game.state.c_str());
    for (int i = 0; i < 40000 && !(game.rail && !game.rail->net.paths.empty() && game.lines && game.timetable && game.stops); i++) picture();
    CHECK(game.app.map && game.app.map->part && game.app.map->part->n == 1, "the map's part is loaded");
    CHECK(game.rail && game.lines && game.timetable && game.stops, "tracks, lines, timetables and stops are there");
    if (game.rail && game.lines && game.timetable && game.stops) {
      for (int i = 0; i < 100; i++) picture();
      CHECK(game.rail->net.paths.size() == piecesKnown + 2, "the part's network has the cut and the new piece: %zu (the map's %zu)", game.rail->net.paths.size(), piecesKnown);
      CHECK(!game.railEdit || !game.railEdit->edits.result.edited, "nothing of it applied as a patch");
      bool drawnAnew = false;
      for (const auto& [key, tile] : game.app.tiles->tiles)
        for (const auto& o : tile->overlays) drawnAnew = drawnAnew || o.first == "rails";
      CHECK(!drawnAnew, "no track drawn anew: the rails are in the tiles");
      for (int i = 0; i < 400 && !game.busLines; i++) picture();
      CHECK(game.busLines != nullptr, "the city buses' lines still fit the stops (the part's stop places after the map's)");
      int lineE = -1;
      for (size_t i = 0; i < game.lines->lines.size(); i++)
        if (game.lines->lines[i].ref == "E1") lineE = static_cast<int>(i);
      CHECK(lineE >= 0 && game.lines->lines[static_cast<size_t>(lineE)].stops.size() == 2, "the line E1 is the map's");
      for (int i = 0; i < 400 && lineE >= 0 && !game.timetable->tram(lineE); i++) picture();
      CHECK(lineE >= 0 && game.timetable->tram(lineE) != nullptr, "its timetable is the map's");
      if (lineE >= 0) {
        const LineJson ln = game.lines->lines[static_cast<size_t>(lineE)];
        const std::array<double, 5> markB = at(game.rail->net.paths[static_cast<size_t>(ln.stops[1].first)].pts, ln.stops[1].second);
        bool came = false, overSwitch = false, stood = false;
        double closest = 1e9;
        for (int i = 0; i < 20 * 60 * 12 && !stood; i++) {
          if (i % 2000 == 0) std::printf("the game with the part, picture %d\n", i);
          picture();
          for (const auto& v : game.rail->vehicles) {
            if (!v->line || v->line->index != lineE) continue;
            came = true;
            if (v->path == ln.stops[1].first) overSwitch = true;
            RailSample smp;
            game.rail->net.sample(v->path, v->s, smp);
            closest = std::min(closest, std::hypot(smp.x - markB[0], smp.z - markB[2]));
            if (v->path == ln.stops[1].first && std::abs(v->s - ln.stops[1].second) < 4 && v->speed < 0.3) stood = true;
          }
        }
        CHECK(came, "with the part: a tram of the new line came");
        CHECK(overSwitch, "with the part: it ran over the switch onto the new track");
        CHECK(stood, "with the part: it stood at the new stop (closest %.0f m)", closest);
      }
    }
    plat::native::unmount(plat::locationBase() + "map/map.json");
    plat::native::unmount(plat::locationBase() + "map/parts/");
    std::filesystem::remove_all(out);
  }
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("game_rails_test: ok\n");
  return 0;
}
