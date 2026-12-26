// SPDX-License-Identifier: AGPL-3.0-only
/**
 * World rules in the game, on the real map (slice N7 of docs/EDITOR.md 5.8): the editor is opened where the car
 * stands, an area of 400 m round it is drawn, and
 *
 *  - the preview of each rule says how many roads of the loaded map it changes (printed – it finds some);
 *  - a limit of 30 for the residential streets in town of the area: the world's roads follow – exactly those the
 *    preview named, no other road;
 *  - a kerb of 0.16 m and a verge of 3 m in the area: the roads' kerbs follow, their picture is made anew (how many
 *    roads and how long it took is printed);
 *  - the lamps 20 m apart in the area: the loaded tiles' lists have more lamps there;
 *  - the tapers where lanes end, on the whole loaded map: the joints' cuts follow;
 *  - everything undone: the world as the map has it again; "World rules" of the panel More shows the cards.
 *
 * It needs every layer of the game (no "LINK" line) and a graphics context.  The map:
 * /home/user/driving-simulator/public/map – without it, nothing to test.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "game/game.h"
#include "patch/store.h"
#include "patch/worldrules.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "spatial/grid.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
#include "world/gonecheck.h"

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
  if (!plat::gl::createContext("game_editor_rules_test", 800, 450)) {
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
    for (int i = 0; i < 60; i++) picture();
    ed::Editor& ed = *game.editor;
    World& w = *game.app.world;
    // (the longest picture while a change was made anew: what the player would see as a freeze)
    double longest = 0;
    const auto settle = [&] {
      longest = 0;
      Task<void> done = ed.settled();
      for (int i = 0; i < 200000 && !done.done(); i++) {
        const double t = plat::nowMs();
        picture();
        longest = std::max(longest, plat::nowMs() - t);
      }
      plat::native::wait(std::move(done));
      for (int i = 0; i < 5; i++) picture();
    };
    std::printf("%zu roads, %zu tiles loaded; the car at %.0f %.0f\n", w.allEdges.size(), game.app.tiles->tiles.size(), px, pz);

    // --- the area round the car ---
    const double R = 200;
    CHECK(ed.addArea({px - R, pz - R, px + R, pz - R, px + R, pz + R, px - R, pz + R}, Json::makeObject()), "the area");
    patch::RuleScope area;
    area.area = ed.areas()[0].p;
    ed.select(std::nullopt);

    // --- what each rule would change ---
    for (const patch::RuleDef& def : patch::ruleDefs()) {
      const double v = def.key == std::string("limit") ? 30 : def.key == std::string("gen.lamps") ? 20 : def.key == std::string("gen.taper") ? 30 : std::min(def.max, def.min + 3 * def.step + 0.07);
      const double t0 = plat::nowMs();
      const size_t all = ed.rulePreview(def.key, v, {}).size();
      const size_t here = ed.rulePreview(def.key, v, area).size();
      std::printf("  %-14s %-6g changes %5zu roads of the loaded map, %4zu in the area (%.0f ms)\n", def.key, v, all, here, plat::nowMs() - t0);
      // (2.6.x roads: gen.woodEdge changes no road – the tiles' trees; editor_rules26x_test)
      if (def.key != std::string("gen.taper") && def.key != std::string("gen.woodEdge")) CHECK(here > 0 && all >= here, "%s changes something", def.key);
    }

    // --- the limit of the residential streets in town of the area ---
    patch::RuleScope streets = area;
    streets.cls = {RESIDENTIAL};
    streets.urban = 1;
    const std::vector<patch::RulePlace> named = ed.rulePreview("limit", 30, streets);
    std::map<int, double> limits;
    for (const Edge* e : w.allEdges) limits[e->id] = e->maxF;
    CHECK(ed.addRule("limit", 30, streets), "the limit's rule");
    settle();
    std::set<int> changed;
    for (const Edge* e : w.allEdges)
      if (limits.count(e->id) && limits[e->id] != e->maxF) changed.insert(e->id);
    std::set<int> expected;
    for (const patch::RulePlace& p : named) expected.insert(p.edge);
    CHECK(!changed.empty() && changed == expected, "exactly the roads the preview named: %zu changed, %zu named", changed.size(), expected.size());
    for (int id : changed) CHECK(w.edges[id]->maxF == 30 && w.edges[id]->cls == RESIDENTIAL, "a street of 30");

    // --- kerbs and verges: the records and the picture ---
    const std::vector<patch::RulePlace> kerbed = ed.rulePreview("gen.kerb", 0.16, area);
    double t0 = plat::nowMs();
    CHECK(ed.addRule("gen.kerb", 0.16, area), "the kerb's rule");
    settle();
    std::printf("kerbs of %zu roads made anew in %.0f ms, the longest picture %.0f ms (%zu roads in the picture made anew)\n", kerbed.size(), plat::nowMs() - t0, longest, ed.roadRegen() ? ed.roadRegen()->roads() : 0);
    int high = 0;
    for (const patch::RulePlace& p : kerbed)
      if (const Edge* e = w.edges[p.edge]) high += std::abs(e->kerbL - 0.16) < 1e-6 || std::abs(e->kerbR - 0.16) < 1e-6;
    CHECK(!kerbed.empty() && high == static_cast<int>(kerbed.size()), "the kerbs are 0.16 m high: %d of %zu", high, kerbed.size());
    CHECK(ed.roadRegen() && ed.roadRegen()->roads() >= kerbed.size() && !ed.roadRegen()->tilesTouched().empty(), "their picture is made anew");
    t0 = plat::nowMs();
    CHECK(ed.addRule("gen.verge", 3, area), "the verge's rule");
    settle();
    std::printf("verges: %zu roads in the picture made anew, %.0f ms\n", ed.roadRegen() ? ed.roadRegen()->roads() : 0, plat::nowMs() - t0);
    CHECK(ed.ruleVerges(*w.edges[kerbed[0].edge])[0] == 3, "the mesher is given the rule's verge");

    // --- the lamps of the loaded tiles ---
    const auto lamps = [&] {
      int n = 0;
      for (const auto& [key, tile] : game.app.tiles->tiles)
        for (const TileObject& o : tile->header.objects)
          if (o.k == "lamp" && std::abs(o.x - px) < R && std::abs(o.z - pz) < R) n++;
      return n;
    };
    const int lampsBefore = lamps();
    CHECK(ed.addRule("gen.lamps", 20, area), "the lamps' rule");
    settle();
    const int lampsAfter = lamps();
    std::printf("lamps in the area: %d → %d\n", lampsBefore, lampsAfter);
    CHECK(lampsAfter > lampsBefore, "closer together: more lamps");

    // --- the tapers, on all of the loaded map ---
    // (one place per end of a road whose cut the rule changes: where the joint is, the cut now and the one to come)
    const std::vector<patch::RulePlace> joints = ed.rulePreview("gen.taper", 30, {});
    std::map<int, std::pair<double, double>> cuts;
    for (const patch::RulePlace& p : joints) cuts[p.edge] = {w.edges[p.edge]->cutA, w.edges[p.edge]->cutB};
    std::set<int> across;
    const auto chunkOf = [](const Node* n) { return tileKey(gridIndex(n->x, CHUNK), gridIndex(n->z, CHUNK)); };
    for (const patch::RulePlace& p : joints)
      if (const Edge* e = w.edges[p.edge]; e && chunkOf(e->a) != chunkOf(e->b)) across.insert(p.edge);
    t0 = plat::nowMs();
    CHECK(ed.addRule("gen.taper", 30, {}), "the taper's rule");
    settle();
    // every end the preview named has the cut it said – also where the road reaches into another chunk
    int given = 0, missed = 0;
    for (const patch::RulePlace& p : joints) {
      const Edge* e = w.edges[p.edge];
      if (!e) continue;
      const bool atA = std::hypot(e->a->x - p.x, e->a->z - p.z) <= std::hypot(e->b->x - p.x, e->b->z - p.z);
      const double cut = atA ? e->cutA : e->cutB;
      if (std::fabs(cut - p.now) <= 0.011) {
        given++;
      } else {
        missed++;
        std::printf("  not as the preview said: road %d (end %s, chunks %s / %s), cut %.2f – the preview %.2f → %.2f\n", p.edge, atA ? "a" : "b", chunkOf(e->a).c_str(), chunkOf(e->b).c_str(),
                    cut, p.was, p.now);
      }
    }
    std::printf("tapers: %zu ends named (%zu roads across two chunks), %d as said (%.0f ms in all, the longest picture %.0f ms; %zu roads' picture waits for their tiles)\n", joints.size(),
                across.size(), given, plat::nowMs() - t0, longest, ed.picturesLater());
    CHECK(!joints.empty() && missed == 0, "every road the preview names gets its taper: %d of %zu not", missed, joints.size());
    CHECK(!across.empty(), "some of them reach into another chunk (what this is about)");
    CHECK(ed.ruleProgress().second == 0, "nothing left to make anew");
    // (it used to be made anew all at once: 157 s on the PineTab; now a piece at a time, about 0.85 s at most there)
    CHECK(longest < 2500, "no picture longer than 2.5 s: %.0f ms", longest);

    // --- the panel ---
    game.editorShell->openPanel("rules");
    for (int i = 0; i < 3; i++) picture();
    CHECK(ui.querySelectorAll(".ed-rule").size() == patch::ruleDefs().size() && ui.querySelectorAll(".ed-rule-item").size() == 5, "the cards and the five rules in force: %zu",
          ui.querySelectorAll(".ed-rule-item").size());

    // --- all undone ---
    for (int i = 0; i < 5; i++) ed.undo();
    settle();
    CHECK(ed.worldRules().list.empty() && lamps() == lampsBefore, "undone: no rule, the map's lamps (%d)", lamps());
    for (int id : changed) CHECK(w.edges[id] && w.edges[id]->maxF == limits[id], "the map's limit again");
    for (const patch::RulePlace& p : kerbed)
      if (const Edge* e = w.edges[p.edge]) CHECK(e->kerbL <= 0.12 + 1e-9 && e->kerbR <= 0.12 + 1e-9, "the map's kerbs again");
    for (const auto& [id, was] : cuts)
      if (const Edge* e = w.edges[id]) CHECK(std::abs(e->cutA - was.first) < 0.02 && std::abs(e->cutB - was.second) < 0.02, "the map's cuts again");

    game.editorShell->leaveBtn.click();
    if (const dom::El dialog = ui.querySelector(".ed-dialog"); dialog && !dialog.hidden()) dialog.querySelectorAll(".ed-btn")[1].click();
    for (int i = 0; i < 20; i++) picture();
  }
  if (failures) {
    std::printf("%d failures\n", failures);
    return 1;
  }
  std::printf("game_editor_rules_test: all passed\n");
  return 0;
}
