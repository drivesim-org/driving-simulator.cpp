// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2+1 roads in the game (2.5.0, lane z – docs/EDITOR.md 5.5 "as built (2.5.0, lane z)"), on the real map:
 *
 *  - a road outside the towns near the start: in the editor, on its section strip, the preset "2+1 road" – the road
 *    cut into stretches, three lanes each, the passing lane changing sides; the paint made anew; the preset again on
 *    a stretch: its passing lane goes over to the other side (undone); Done – saved, back in the drive;
 *  - the traffic: a car behind a slow one goes over onto the passing lane, past it, and back to the right.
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
#include "editor/tools/section.h"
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

/** the 2+1 stretches within `r` of (x, z) */
std::vector<Edge*> passingNear(World& world, double x, double z, double r) {
  std::vector<Edge*> out;
  world.edgesInBox(x - r, z - r, x + r, z + r, [&](Edge& e) {
    if (e.flags & EF_PASSING) out.push_back(&e);
  });
  return out;
}

Lane* laneOf(LaneGraph& g, const Edge& e, int dir, int idx) {
  const LaneGraph::EdgeLanes* el = g.edgeLanes[e.id];
  if (!el) return nullptr;
  for (Lane* l : dir > 0 ? el->fwd : el->back)
    if (l->idx == idx) return l;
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
  plat::native::setViewport(390, 844, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_passing_test", 390, 844)) {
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

    // --- a road outside the towns near by: one lane each way, long enough, nothing on it ---
    const Edge* found = nullptr;
    double best = 1e300;
    for (const double minLen : {600.0, 400.0}) {
      world.edgesInBox(px - 2500, pz - 2500, px + 2500, pz + 2500, [&](Edge& e) {
        if (e.lanesF != 1 || e.lanesB != 1 || e.len < minLen || e.a == e.b || (e.flags & EF_URBAN) || (e.flags & (EF_BRIDGE | EF_TUNNEL | EF_ROUNDABOUT | EF_LINK | EF_DUAL)) || e.calm || e.narrow) return;
        if (!LaneGraph::drivable(e, true) || e.cls < PRIMARY || e.cls > UNCLASSIFIED || !e.a || !e.b || e.a->stub || e.b->stub) return;
        PolySample mid;
        samplePolyline(e.pl, e.len / 2, mid);
        const double d = std::hypot(mid.x - px, mid.z - pz);
        if (d < best) {
          best = d;
          found = &e;
        }
      });
      if (found) break;
    }
    CHECK(found != nullptr, "a road outside the towns near by");
    if (!found) return 1;
    const int road = found->id;
    const double length = found->len;
    std::printf("road %d (%s): %.0f m, %.1f m wide, %.0f m from the start\n", road, found->name.c_str(), found->len, found->width, best);

    // --- the editor: the preset "2+1 road" on its section strip ---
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
    const auto preset = [&]() -> dom::El {
      const dom::El presets = shell.inspector.querySelector(".ed-sec-presets");
      if (!presets) return dom::El();
      presets.click();
      for (int i = 0; i < 3; i++) picture();
      return shell.inspector.querySelector(".ed-sec-preset-twoPlusOne");
    };
    std::printf("- selecting the road\n");
    ed.others.clear();
    ed.select(ed::edgeThing(*found, mid.x, mid.y, mid.z));
    shell.refresh();
    for (int i = 0; i < 3; i++) picture();
    dom::El button = preset();
    CHECK(button && button.textContent() == "2+1 road (alternating overtaking lane)", "the preset \"%s\"", button ? button.textContent().c_str() : "(none)");
    if (!button) return 1;
    std::printf("- pressing the preset\n");
    button.click();
    settle();
    shell.refresh();
    for (int i = 0; i < 3; i++) picture();
    std::vector<Edge*> parts = passingNear(world, mid.x, mid.z, length);
    const size_t expected = static_cast<size_t>(std::max(2.0, std::round(length / ed::PASSING_STRETCH)));
    CHECK(parts.size() == expected, "%zu stretches (%zu)", parts.size(), expected);
    if (parts.size() < 2) return 1;
    int forward = 0, backward = 0;
    for (const Edge* p : parts) {
      forward += p->lanesF == 2 && p->lanesB == 1 ? 1 : 0;
      backward += p->lanesF == 1 && p->lanesB == 2 ? 1 : 0;
      std::printf("  stretch %d: %.0f m, %d/%d lanes\n", p->id, p->len, p->lanesF, p->lanesB);
    }
    CHECK(forward + backward == static_cast<int>(parts.size()) && std::abs(forward - backward) <= 1 && forward >= 1, "the passing lane changing sides (%d forwards, %d backwards)", forward, backward);
    CHECK(ed.selected && ed.selected->kind == "edge" && ed.selected->record.at("f&8192").asNum() == 1, "a stretch selected");
    // the stretch with its passing lane forwards (the first one)
    Edge* first = nullptr;
    for (Edge* p : parts)
      if (p->lanesF == 2 && (!first || p->len > first->len)) first = p;
    if (!first) return 1;
    {
      PolySample at;
      samplePolyline(first->pl, first->len - 60, at);
      const size_t paint = overlayNear(game, "mark", at.x, at.z, 40);
      CHECK(paint >= 40, "the paint made anew (%zu points before the passing lane's end)", paint);
    }
    // --- the preset again on a stretch: the passing lane goes over to the other side ---
    if (ed.selected && ed.selected->ref.n >= 0) {
      const int sel = ed.selected->ref.n;
      const int f0 = world.edges[sel]->lanesF;
      button = preset();
      CHECK(button, "the preset on a stretch");
      if (button) {
        button.click();
        settle();
        const Edge* now = world.edges[sel];
        CHECK(now && now->lanesF == 3 - f0 && (now->flags & EF_PASSING), "its passing lane on the other side (%d → %d)", f0, now ? now->lanesF : -1);
        ed.undo();
        settle();
        now = world.edges[sel];
        CHECK(now && now->lanesF == f0, "undone");
      }
    }

    // --- Done ---
    std::printf("- Done\n");
    shell.doneBtn.click();
    if (const dom::El dialog = ui.querySelector(".ed-dialog"); dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    for (int i = 0; i < 60; i++) picture();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive (%s)", game.state.c_str());
    parts = passingNear(world, mid.x, mid.z, length);
    CHECK(parts.size() == expected, "in the drive too (%zu)", parts.size());
    first = nullptr;
    for (Edge* p : parts)
      if (p->lanesF == 2 && (!first || p->len > first->len)) first = p;
    if (!first) return 1;

    // --- the traffic ---
    std::printf("- the traffic\n");
    Traffic& traffic = *game.traffic;
    traffic.clear();
    traffic.targetCount = 0;
    Lane* right = laneOf(lanes, *first, 1, 0);
    Lane* left = laneOf(lanes, *first, 1, 1);
    CHECK(right && left, "the stretch's two lanes forwards");
    if (!right || !left) return 1;
    PolySample side;
    samplePolyline(first->pl, first->len / 2, side);
    const PlayerState player{.x = side.x + side.tz * 40, .y = side.y, .z = side.z - side.tx * 40, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
    const double DT = 1.0 / 30;
    const auto alive = [&](const TrafficCar* c) { return c && std::find(traffic.cars.begin(), traffic.cars.end(), c) != traffic.cars.end(); };
    TrafficCar* slow = traffic.addCar(*right, 45, false, std::nullopt);
    TrafficCar* fast = traffic.addCar(*right, 6, false, std::nullopt);
    CHECK(slow && fast, "two cars");
    if (!slow || !fast) return 1;
    slow->temper = 0.3;
    slow->v = 5;
    fast->temper = 1;
    fast->v = 13;
    bool onPassing = false, passed = false;
    for (int step = 0; step < 30 * 60 && alive(fast) && alive(slow); step++) {
      game.signals->update(DT);
      traffic.update(DT, player);
      if (!alive(fast) || !alive(slow)) break;
      if (fast->lane == left) onPassing = true;
      if (fast->lane == right && slow->lane == right && fast->s > slow->s) passed = true;
      if (fast->lane && fast->lane->edge != first) break;
    }
    std::printf("overtaking: on the passing lane %d, ahead on the right %d\n", onPassing, passed);
    CHECK(onPassing, "the fast car went over onto the passing lane");
    CHECK(passed, "and came back in ahead of the slow one");
  }
  forgetDevice();
  if (failures) {
    std::printf("game_passing_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_passing_test: ok");
  return 0;
}
