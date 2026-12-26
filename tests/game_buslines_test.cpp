// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The buses' lines in the game (2.5.0, lane z – docs/EDITOR.md 5.8 "as built (2.5.0, lane z)"), on the real map:
 *
 *  - in the editor, a new bus line over three bus stops near the start (and the line back): routed over the roads,
 *    listed in the panel "Rails, stops and lines", its sheet with its three stops; a stop taken out and put in again;
 *  - Done – saved; in the drive the game's lines have it, the traffic's buses run it (a bus put on its first road
 *    takes it) and its headway is in the timetables (the timed buses bring its buses).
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
#include "editor/tools/busline.h"
#include "game/railedit.h"
#include "sim/timetable.h"
#include "world/buslines.h"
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
  if (!plat::gl::createContext("game_buslines_test", 390, 844)) {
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
    (void)world;

    // --- the bus lines read (the map's, as the base of the patches') ---
    for (int i = 0; i < 600 && !(game.railEdit && game.railEdit->busesRead); i++) picture();
    CHECK(game.railEdit && game.railEdit->busesRead, "the bus lines read");
    if (!game.railEdit || !game.railEdit->busesRead) return 1;
    const size_t mapLines = game.busLines ? game.busLines->lines.size() : 0;
    std::printf("the map's bus lines: %zu\n", mapLines);
    const std::shared_ptr<const StopsJson> stops = game.railEdit->buses.base.stops;
    CHECK(stops && !stops->places.empty(), "the stops");
    if (!stops) return 1;
    // the bus stops near the start, nearest first
    std::vector<std::pair<double, int>> near;
    for (size_t i = 0; i < stops->places.size(); i++) {
      const auto& p = stops->places[i];
      if (!(std::get<2>(p) & STOP_FLAG_BUS)) continue;
      const double d = std::hypot(std::get<3>(p) - px, std::get<4>(p) - pz);
      if (d < 1500) near.emplace_back(d, static_cast<int>(i));
    }
    std::sort(near.begin(), near.end());
    std::printf("%zu bus stops within 1.5 km\n", near.size());
    CHECK(near.size() >= 3, "three bus stops near by");
    if (near.size() < 3) return 1;

    std::printf("- entering the editor\n");
    game.enterEditor(px, game.mpos[1], pz);
    CHECK(game.state == "edit" && game.editor, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 40; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    ed::BusLineEditor* be = busEditor(game);
    CHECK(be != nullptr, "the editor's bus lines");
    if (!be) return 1;
    // three stops, 150 m apart at least, with a way between them (tried in turn)
    std::vector<int> chosen;
    for (size_t a = 0; a < near.size() && chosen.empty() && a < 10; a++)
      for (size_t b = 0; b < near.size() && chosen.empty() && b < 14; b++)
        for (size_t c = 0; c < near.size() && chosen.empty() && c < 14; c++) {
          const int A = near[a].second, B = near[b].second, C = near[c].second;
          const auto dist = [&](int i, int j) {
            return std::hypot(std::get<3>(stops->places[static_cast<size_t>(i)]) - std::get<3>(stops->places[static_cast<size_t>(j)]), std::get<4>(stops->places[static_cast<size_t>(i)]) - std::get<4>(stops->places[static_cast<size_t>(j)]));
          };
          if (A == B || B == C || A == C || dist(A, B) < 150 || dist(B, C) < 150 || dist(A, C) < dist(A, B)) continue;
          std::string why;
          if (be->addLine({A, B, C}, "", "#0069b4", patch::Headway{5 * 3600, 24 * 3600, 10}, true, &why)) chosen = {A, B, C};
        }
    CHECK(chosen.size() == 3, "a new line over three bus stops");
    if (chosen.size() != 3) return 1;
    for (int i = 0; i < 5; i++) picture();
    const patch::BusResult& r = be->now();
    const int line = static_cast<int>(mapLines);
    CHECK(r.lines && r.lines->lines.size() == mapLines + 2 && r.broken.empty(), "two lines more, both with a way (%zu)", r.lines ? r.lines->lines.size() : 0);
    if (!r.lines || r.lines->lines.size() != mapLines + 2) return 1;
    const BusLineJson& lj = r.lines->lines[static_cast<size_t>(line)];
    std::printf("line %s: %s → %s, %zu ways\n", lj.ref.c_str(), lj.from.c_str(), lj.to.c_str(), lj.w.size());
    CHECK(lj.st.size() == 9 && static_cast<int>(lj.st[0]) == chosen[0] && static_cast<int>(lj.st[6]) == chosen[2], "its stops");
    CHECK(ed.selected && ed.selected->kind == "busline", "selected");
    // the panel lists it, its sheet has its stops
    shell.openPanel("transit");
    for (int i = 0; i < 3; i++) picture();
    dom::El listed;
    for (const dom::El& b : shell.panel.querySelectorAll(".ed-bus-line"))
      if (b.dataset("line") == std::to_string(line)) listed = b;
    CHECK(listed, "listed in the panel");
    if (listed) {
      ed.selected = std::nullopt;
      listed.click();
      for (int i = 0; i < 3; i++) picture();
    }
    shell.refresh();
    CHECK(ed.selected && ed.selected->kind == "busline" && shell.inspector.querySelectorAll(".ed-bus-call").size() == 3, "its sheet: three stops (%zu)", shell.inspector.querySelectorAll(".ed-bus-call").size());
    CHECK(be->removeCall(line, 1) && be->now().calls[static_cast<size_t>(line)].size() == 2, "the middle one taken out");
    CHECK(be->addCall(line, chosen[1]) && be->now().calls[static_cast<size_t>(line)].size() == 3, "put in again");

    // --- Done ---
    std::printf("- Done\n");
    shell.doneBtn.click();
    if (const dom::El dialog = ui.querySelector(".ed-dialog"); dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    for (int i = 0; i < 60; i++) picture();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive (%s)", game.state.c_str());
    CHECK(game.busLines && game.busLines->lines.size() == mapLines + 2 && !game.busLines->lines[static_cast<size_t>(line)]->ways.empty(), "the game's lines have it");
    CHECK(game.traffic->busLines() == game.busLines.get(), "the traffic runs them");
    if (!game.busLines || game.busLines->lines.size() != mapLines + 2) return 1;
    // its headway in the timetables (read again with it)
    for (int i = 0; i < 400 && !(game.timetable && game.timetable->bus(line)); i++) picture();
    CHECK(game.timetable && game.timetable->bus(line) && !game.timetable->bus(line)->patterns.empty(), "its timetable: a trip every 10 minutes");
    CHECK(game.traffic->busSchedule && game.traffic->busSchedule->timed(line), "its buses come by the timetable");
    // a bus put onto its first road takes it
    {
      const BusLine& bl = *game.busLines->lines[static_cast<size_t>(line)];
      const int32_t w0 = bl.ways[0];
      const LaneGraph::EdgeLanes* el = w0 / 2 < static_cast<int>(lanes.edgeLanes.size()) ? lanes.edgeLanes[w0 / 2] : nullptr;
      Lane* start = el ? ((w0 & 1) == 0 ? (el->fwd.empty() ? nullptr : el->fwd[0]) : (el->back.empty() ? nullptr : el->back[0])) : nullptr;
      CHECK(start, "the lane of its first way (loaded)");
      if (start) {
        Traffic& traffic = *game.traffic;
        traffic.clear();
        TrafficCar* bus = traffic.addCar(*start, std::min(5.0, start->len / 2), true);
        // (timed lines' buses do not come by chance: one put there takes a line of its way – this one, or the map's)
        bool ours = false;
        for (const BusLines::At& at : game.busLines->at(w0)) ours = ours || at.line->index == line;
        CHECK(ours, "its first way is known to run it");
        CHECK(bus && bus->bus, "a bus there");
        if (bus) traffic.removeCar(bus);
      }
    }
  }
  forgetDevice();
  if (failures) {
    std::printf("game_buslines_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_buslines_test: ok");
  return 0;
}
