// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Bus lanes in the game (2.4.0, lane u – docs/EDITOR.md 5.5 "as built (2.4.0, lane u)"), on the real map:
 *
 *  - a street in town near the start: in the editor, on its section strip, the preset "Main road with bus lanes" –
 *    two lanes a way, the outer ones bus lanes; the strip shows them; the world's road and its lanes have them at
 *    once, the paint is made anew ("BUS" and the broad line in the overlay), and a Zeichen 245 stands at the start of
 *    each; Done – saved, back in the drive;
 *  - the traffic: a car on the lane beside the bus lane drives on and never into it; a bus there moves over into it;
 *  - the player in a car along the bus lane gets the violation `busLane` (its text in English); along the lane
 *    beside it, nothing.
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

/** posts with a 245 within `r` of (x, z) in the loaded tiles */
int signs245Near(Game& game, double x, double z, double r) {
  int n = 0;
  for (auto& entry : game.app.tiles->tiles)
    for (const SignPost& p : entry.second->header.signs) {
      if (std::hypot(p.x - x, p.z - z) > r) continue;
      for (const std::string& s : p.s)
        if (s.substr(0, s.find(':')) == "245") n++;
    }
  return n;
}

/** the player's car along a lane from `from` to `to` (m), as the rule monitor of the game sees it: what it reported */
std::vector<std::string> driveAlong(Game& game, const Lane& lane, double from, double to) {
  RuleMonitor& rules = *game.rules;
  const size_t before = rules.log.size();
  const double DT = 1.0 / 30, speed = 8;
  for (double d = from; d < to; d += speed * DT) {
    PolySample p;
    lanePoint(lane, d, p);
    PlayerSnapshot snap;
    snap.x = p.x;
    snap.y = p.y;
    snap.z = p.z;
    snap.yaw = std::atan2(-p.tx, -p.tz);
    snap.speed = speed;
    snap.indicator = 0;
    snap.hazard = false;
    snap.lookYaw = 0;
    snap.seatbelt = true;
    snap.handbrake = 0;
    snap.stalled = false;
    snap.hitScenery = 0;
    snap.length = 4.3;
    rules.update(DT, snap, {});
  }
  std::vector<std::string> out;
  for (size_t i = before; i < rules.log.size(); i++) out.push_back(rules.log[i].id);
  return out;
}

bool has(const std::vector<std::string>& list, const std::string& id) {
  for (const std::string& s : list)
    if (s == id) return true;
  return false;
}

std::string joined(const std::vector<std::string>& list) {
  std::string out;
  for (const std::string& s : list) out += (out.empty() ? "" : ", ") + s;
  return out;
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
  if (!plat::gl::createContext("game_bus_lanes_test", 390, 844)) {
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

    // --- a street in town near by: one lane each way, long enough, junctions at both ends, nothing on it ---
    const Edge* found = nullptr;
    double best = 1e300;
    world.edgesInBox(px - 500, pz - 500, px + 500, pz + 500, [&](Edge& e) {
      if (e.lanesF != 1 || e.lanesB != 1 || e.len < 150 || e.a == e.b || !(e.flags & EF_URBAN) || (e.flags & (EF_BRIDGE | EF_TUNNEL | EF_ROUNDABOUT | EF_LINK)) || e.calm || e.narrow) return;
      if (!LaneGraph::drivable(e, true) || e.cls < PRIMARY || e.cls > RESIDENTIAL) return;
      if (!e.a || !e.b || e.a->stub || e.b->stub || e.a->arms.size() < 3 || e.b->arms.size() < 3) return;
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
    std::printf("road %d (%s): %.0f m, %.1f m wide, %.0f m from the start\n", street, found->name.c_str(), found->len, found->width, best);

    // --- the editor: the preset "Main road with bus lanes" on its section strip ---
    PolySample mid;
    samplePolyline(found->pl, found->len / 2, mid);
    std::printf("- entering the editor\n");
    game.enterEditor(mid.x, mid.y, mid.z);
    CHECK(game.state == "edit" && game.editor, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 40; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    const auto settle = [&] {
      for (int i = 0; i < 3000 && ed.netBusy > 0; i++) picture();
      plat::native::wait(ed.settled());
      for (int i = 0; i < 5; i++) picture();
    };
    std::printf("- selecting the road\n");
    ed.others.clear();
    ed.select(ed::edgeThing(*found, mid.x, mid.y, mid.z));
    shell.refresh();
    for (int i = 0; i < 3; i++) picture();
    const dom::El presets = shell.inspector.querySelector(".ed-sec-presets");
    CHECK(presets, "the strip's presets");
    if (!presets) return 1;
    std::printf("- opening the presets\n");
    presets.click();
    for (int i = 0; i < 3; i++) picture();
    const dom::El preset = shell.inspector.querySelector(".ed-sec-preset-busLanes");
    CHECK(preset && preset.textContent() == "Main road with bus lanes", "the preset \"%s\"", preset ? preset.textContent().c_str() : "(none)");
    if (!preset) return 1;
    std::printf("- pressing the preset\n");
    preset.click();
    settle();
    shell.refresh();
    for (int i = 0; i < 3; i++) picture();
    const Edge* e = world.edges[street];
    CHECK(e && e->lanesF == 2 && e->lanesB == 2 && e->busLanes == (BL_FORWARD | BL_BACKWARD), "the world's road: two lanes a way, bus lanes (%d)", e ? e->busLanes : -1);
    if (!e || !busLaneOf(*e, 1)) return 1;
    CHECK(shell.inspector.querySelectorAll(".ed-sec-lane.ed-sec-bus").size() == 2, "the strip shows two bus lanes");
    const LaneGraph::EdgeLanes* el = lanes.edgeLanes[street];
    CHECK(el && el->fwd.size() == 2 && el->fwd[0]->bus && !el->fwd[1]->bus && el->back.size() == 2 && el->back[0]->bus, "its lanes: the outer ones bus lanes");
    if (!el || el->fwd.size() != 2) return 1;
    {
      PolySample at;
      samplePolyline(e->pl, e->len / 2, at);
      const size_t paint = overlayNear(game, "mark", at.x, at.z, 40);
      CHECK(paint >= 40, "the paint made anew (%zu points round its middle)", paint);
      PolySample a, b;
      samplePolyline(e->pl, e->cutA + 3, a);
      samplePolyline(e->pl, e->len - e->cutB - 3, b);
      const int atA = signs245Near(game, a.x, a.z, 15), atB = signs245Near(game, b.x, b.z, 15);
      CHECK(atA >= 1 && atB >= 1, "a Zeichen 245 at the start of each (%d, %d)", atA, atB);
    }

    // --- Done ---
    std::printf("- Done\n");
    shell.doneBtn.click();
    if (const dom::El dialog = ui.querySelector(".ed-dialog"); dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    for (int i = 0; i < 60; i++) picture();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive (%s)", game.state.c_str());
    e = world.edges[street];
    el = lanes.edgeLanes[street];
    CHECK(e && e->busLanes == (BL_FORWARD | BL_BACKWARD) && el && el->fwd.size() == 2 && el->fwd[0]->bus, "in the drive too");
    if (!e || !el || el->fwd.size() != 2) return 1;
    Lane* bus = el->fwd[0];
    Lane* other = el->fwd[1];

    // --- the traffic ---
    std::printf("- the traffic\n");
    Traffic& traffic = *game.traffic;
    traffic.clear();
    traffic.targetCount = 0;
    // (the player stands still 40 m beside the road's middle: near enough that the traffic keeps its cars, out of their way)
    PolySample side;
    samplePolyline(e->pl, e->len / 2, side);
    const PlayerState player{.x = side.x + side.tz * 40, .y = side.y, .z = side.z - side.tx * 40, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
    const double DT = 1.0 / 30;
    // (the traffic takes away a car that stands too long: not looked at after that)
    const auto alive = [&](const TrafficCar* c) { return c && std::find(traffic.cars.begin(), traffic.cars.end(), c) != traffic.cars.end(); };
    {
      int inBus = 0, cars = 0;
      double went = 0;
      for (int k = 0; k < 4; k++) {
        TrafficCar* car = traffic.addCar(*other, 5, false, std::nullopt);
        if (!car) continue;
        cars++;
        double s0 = car->s;
        for (int step = 0; step < 30 * 25 && alive(car) && car->lane == other; step++) {
          game.signals->update(DT);
          traffic.update(DT, player);
          if (!alive(car)) break;
          if (car->lane && car->lane->bus) inBus++;
          if (car->conn && car->conn->to->bus) inBus++;
          if (car->lane == other) went = std::max(went, car->s - s0);
        }
        for (int step = 0; step < 30 * 10 && alive(car); step++) {
          game.signals->update(DT);
          traffic.update(DT, player);
          if (alive(car) && car->lane && car->lane->bus) inBus++;
        }
        if (alive(car)) traffic.removeCar(car);
      }
      std::printf("%d cars beside the bus lane, %.0f m along it at most\n", cars, went);
      CHECK(cars == 4 && went > 50, "cars drove along the lane beside it (%.0f m)", went);
      CHECK(inBus == 0, "a car never went into the bus lane (%d steps in one)", inBus);
    }
    {
      TrafficCar* b = traffic.addCar(*other, 5, true, std::nullopt);
      CHECK(b && b->bus, "a bus on the lane beside it");
      bool moved = false;
      for (int step = 0; alive(b) && step < 30 * 20 && !moved; step++) {
        game.signals->update(DT);
        traffic.update(DT, player);
        moved = alive(b) && b->lane == bus;
      }
      CHECK(moved, "the bus moved over into the bus lane");
      if (alive(b)) traffic.removeCar(b);
    }

    std::printf("- the player\n");
    // --- the player in a car ---
    const std::vector<std::string> along = driveAlong(game, *bus, 3, std::max(4.0, bus->stopAt - BUS_LANE_OPEN - 2));
    CHECK(has(along, "busLane"), "along the bus lane: reported (%s)", joined(along).c_str());
    const std::string title = tr("v.busLane.title", "en");
    CHECK(title == "Drove along a bus lane", "its text: %s", title.c_str());
    const std::vector<std::string> beside = driveAlong(game, *other, 3, std::max(4.0, other->stopAt - BUS_LANE_OPEN - 2));
    CHECK(!has(beside, "busLane"), "along the lane beside it: nothing (%s)", joined(beside).c_str());
  }
  forgetDevice();
  if (failures) {
    std::printf("game_bus_lanes_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_bus_lanes_test: ok");
  return 0;
}
