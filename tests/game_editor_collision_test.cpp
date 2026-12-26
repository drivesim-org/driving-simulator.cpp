// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Collision and patterns of the world editor in the game (slices B3 and B5 – docs/EDITOR.md 5.8, 4.8; lane F), on
 * the real map:
 *
 *  - the street lamps and sign posts near the car: one switched off – the game's collider (Game::onTile) has it no
 *    more, the people on foot walk through; a box round another one;
 *  - an invisible barrier across the road the car stands on: in the collider (the car cannot be put there), and
 *    the traffic sees it standing for good (RoadEvents::placed);
 *  - a field of bollards in rows beside the road, mirrored across the road as copies; kept as a stamp;
 *  - "Done", and the game started again: the barrier, the lamp without collision and the bollards are there.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

#include "core/geom.h"
#include "editor/editor.h"
#include "editor/tools/collision.h"
#include "editor/tools/object.h"
#include "editor/tools/pattern.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "sim/roadevents.h"
#include "ui/editor/library.h"
#include "ui/editor/shell.h"
#include "spatial/grid.h"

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

size_t bollardsNear(Game& g, double x, double z, double r) {
  size_t n = 0;
  for (auto& [key, t] : g.app.tiles->tiles)
    for (const TileObject& o : t->header.objects) n += o.k == "bollard" && std::hypot(o.x - x, o.z - z) < r ? 1 : 0;
  return n;
}

}  // namespace

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_editor_collision_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(ed::STAMPS_KEY);
  plat::native::savedFiles.clear();

  // what the first run made, for the second to find
  double postX = 0, postY = 0, postZ = 0, barX = 0, barY = 0, barZ = 0, barYaw = 0, fieldX = 0, fieldZ = 0;
  size_t bollards = 0;
  for (int run = 0; run < 2 && !failures; run++) {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    dom::native::setRect(ui, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 60;
      game.frame(now);
    };
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
    if (game.state != "drive") return 1;
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    game.vehicle->getModelPosition(game.mpos.data());
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];

    if (run == 1) {
      CHECK(!game.collider->circleBlocked(postX, postY, postZ, 0.2), "the post without collision is still without");
      CHECK(game.collider->circleBlocked(barX, barY, barZ, 0.3), "the barrier is in the way");
      bool block = false;
      for (const auto& [key, boxes] : game.roadEvents->placed)
        for (const PlayerState& b : boxes) block = block || (std::hypot(b.x - barX, b.z - barZ) < 0.1 && b.parked);
      CHECK(block, "the traffic still sees it");
      CHECK(bollardsNear(game, fieldX, fieldZ, 60) == bollards, "the bollards are there: %zu of %zu", bollardsNear(game, fieldX, fieldZ, 60), bollards);
      break;
    }

    game.enterEditor(carX, carY, carZ);
    CHECK(game.state == "edit" && game.editor, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 6000 && !game.app.tiles->settled(); i++) picture();
    for (int i = 0; i < 60; i++) picture();
    ed::Editor& ed = *game.editor;
    const ed::PickWorld w = ed.world();

    // --- a post (a lamp or a sign) near the car: collision off ---
    {
      std::optional<ed::Thing> post;
      for (ed::Thing& t : ed::thingsNear(w, {}, carX, carZ, 300, 400))
        if (!post && (t.kind == "sign" || (t.kind == "object" && t.label == "lamp")) && game.collider->circleBlocked(t.x, t.y, t.z, 0.2)) post = t;
      CHECK(post.has_value(), "a post near the car that is in the way");
      if (!post) return 1;
      postX = post->x;
      postY = post->y;
      postZ = post->z;
      std::printf("the post: a %s at %.1f, %.1f\n", post->kind.c_str(), postX, postZ);
      ed.select(post);
      game.editorShell->refresh();
      dom::El sw;
      for (const dom::El& b : game.editorShell->inspector.querySelectorAll(".ed-btn"))
        if (b.dataset("act") == "collSwitch") sw = b;
      CHECK(sw, "its inspector has the switch of collision");
      if (sw) sw.click();
      else ed::setCollision(ed, {*post}, false);
      for (int i = 0; i < 5; i++) picture();
      CHECK(!game.collider->circleBlocked(postX, postY, postZ, 0.2), "the game's collider has it no more");
      CHECK(ed.undo() && game.collider->circleBlocked(postX, postY, postZ, 0.2), "undone: in the way again");
      CHECK(ed.redo() && !game.collider->circleBlocked(postX, postY, postZ, 0.2), "redone");
    }
    // --- an invisible barrier across the road the car stands on ---
    {
      SurfaceHit hit;
      const bool onRoad = game.app.world->surfaceAt(carX, carZ, carY + 1, hit) && hit.edge;
      CHECK(onRoad, "the car stands on a road");
      if (!onRoad) return 1;
      PolyProjection pr;
      projectOnPolyline(hit.edge->pl, carX, carZ, pr);
      const double s = std::min(hit.edge->len - 2, pr.s + 25 < hit.edge->len ? pr.s + 25 : std::max(1.0, pr.s - 25));
      PolySample at;
      samplePolyline(hit.edge->pl, s, at);
      patch::CollShape bar;
      bar.x = at.x;
      bar.z = at.z;
      bar.y = at.y;
      // (across the road: its length along the road's sideways)
      bar.yaw = std::atan2(-at.tz, at.tx);
      bar.l = std::max(3.0, hit.edge->width);
      bar.w = 0.4;
      CHECK(!game.collider->blocked(at.x, at.y, at.z, std::atan2(-at.tx, -at.tz), 0), "the road there is free");
      CHECK(ed::addShape(ed, bar) && ed.selected && ed.selected->kind == "collider", "a barrier there");
      for (int i = 0; i < 5; i++) picture();
      barX = ed.selected->x;
      barY = ed.selected->y;
      barZ = ed.selected->z;
      barYaw = bar.yaw;
      CHECK(game.collider->blocked(at.x, at.y, at.z, std::atan2(-at.tx, -at.tz), 0) && game.collider->circleBlocked(barX, barY, barZ, 0.3), "a car cannot be put there, nor walk through");
      bool block = false;
      for (const auto& [key, boxes] : game.roadEvents->placed)
        for (const PlayerState& b : boxes) block = block || (std::hypot(b.x - barX, b.z - barZ) < 0.1 && b.parked);
      {
        SurfaceHit there;
        const bool on = game.app.world->surfaceAt(barX, barZ, barY + 1, there);
        CHECK(block, "the traffic sees it standing for good (the surface there: %s, zone %d, edge %s, junction %s; y %.2f)", on ? "found" : "none", there.zone, there.edge ? "yes" : "no", there.node ? "yes" : "no", barY);
      }
      // (2.3.0: a post put down through the screen – "Add" → "Invisible post", then a tap on the picture goes through
      //  the shell's placeTap: the merges of lanes B and C had cut the collision tool out of that chain)
      {
        PolySample p2;
        samplePolyline(hit.edge->pl, std::max(1.0, s - 8), p2);
        const dom::El grid = dom::el("div");
        game.editorShell->things->addMore(grid);
        bool armed = false;
        for (const dom::El& b : grid.querySelectorAll("[data-kind]"))
          if (!armed && b.dataset("kind") == "collider:cyl") {
            b.click();
            armed = true;
          }
        CHECK(armed, "\"Invisible post\" is offered under Add");
        const size_t steps = ed.session.cursor;
        const bool took = game.editorShell->hostOf().placeTap(p2.x, p2.y, p2.z);
        CHECK(took && ed.selected && ed.selected->kind == "collider" && ed.session.cursor == steps + 1, "a tap on the picture puts the post there");
        for (int i = 0; i < 3; i++) picture();
        CHECK(game.collider->circleBlocked(p2.x, p2.y, p2.z, 0.2), "the post is in the way");
        CHECK(ed.undo(), "the post undone");
        for (int i = 0; i < 3; i++) picture();
      }
      // the Collision layer shows it
      ed.showLayer("collision", true);
      game.editorShell->refresh();
      for (int i = 0; i < 3; i++) picture();
      bool drawn = false;
      for (const ed::ShellOutline& o : game.editorShell->hostOf().outlines()) drawn = drawn || o.cls == "coll own";
      CHECK(drawn, "the Collision layer draws it");
      ed.showLayer("collision", false);
      (void)barYaw;
    }
    // --- a field of bollards beside the road, mirrored across it ---
    {
      // a square of 30 m beside the car, off the road
      double fx = carX, fz = carZ;
      bool found = false;
      for (int k = 0; k < 40 && !found; k++) {
        const double a = k * 0.7, r = 40 + k * 4;
        fx = carX + r * std::cos(a);
        fz = carZ + r * std::sin(a);
        SurfaceHit h;
        found = !game.app.world->locate(fx, fz, game.app.tiles->heightAt(fx, fz), 20, h);
      }
      CHECK(found, "a place off the roads near the car");
      fieldX = fx;
      fieldZ = fz;
      ed::FillSpec spec;
      spec.clips = {ed::fillClip("object:bollard")};
      spec.spacing = 5;
      const int n = ed::fillArea(ed, {fx - 15, fz - 15, fx + 15, fz - 15, fx + 15, fz + 15, fx - 15, fz + 15}, spec);
      CHECK(n > 10 && bollardsNear(game, fx, fz, 25) == static_cast<size_t>(n), "a field of %d bollards", n);
      std::vector<ed::Thing> field;
      for (ed::Thing& t : ed::thingsNear(w, {}, fx, fz, 25, 400))
        if (t.label == "bollard") field.push_back(t);
      bool road = false;
      const std::array<double, 4> axis = ed::mirrorAxis(ed, field, road);
      CHECK(ed::mirrorThings(ed, field, axis[0], axis[1], axis[2], axis[3], true), "mirrored as copies (%s)", road ? "across a road" : "north–south");
      CHECK(ed::saveStamp("Bollards", ed::stampClips(field)) && ed::stamps().size() == 1, "kept as a stamp");
      for (int i = 0; i < 5; i++) picture();
      bollards = bollardsNear(game, fx, fz, 60);
      CHECK(bollards >= static_cast<size_t>(n), "%zu bollards there", bollards);
    }

    // --- Done ---
    game.editorShell->doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelectorAll(".ed-btn")[1].click();
    CHECK(game.state == "drive" && game.patchStore && game.patchStore->list.size() == 1, "saved: the drive goes on");
    for (int i = 0; i < 60; i++) picture();
    CHECK(!game.collider->circleBlocked(postX, postY, postZ, 0.2) && game.collider->circleBlocked(barX, barY, barZ, 0.3), "in the drive as in the editor");
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(ed::STAMPS_KEY);
  {
    patch::PatchStore store;
    while (!store.list.empty()) store.remove(store.list[0].id);
  }
  if (failures) {
    std::printf("game_editor_collision_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_editor_collision_test: ok");
  return 0;
}
