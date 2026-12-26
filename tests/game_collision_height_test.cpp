// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A collision shape's height in the game, on the real map (2.6.0, lane s – the user's request 12; docs/EDITOR.md 5.8
 * "Collision"): what the game's own collider (Game::collider – what the car is pushed out of, where somebody on
 * foot cannot go) makes of it.
 *
 *  - a post near the car (a lamp or a sign): its sheet in the editor has the Collision block – how it collides and
 *    "Edit collision"; pressed: one step, the post's own collision off, a shape of its own in hand; resized by the
 *    shape's sheet, the game's collider follows;
 *  - a beam across the road the car stands on: on the ground it stops the car and somebody on foot; its foot lifted
 *    to 3 m by the sheet's row ("Foot above the ground"): the car and the walker pass under it, a lorry does not,
 *    the traffic no longer goes round it;
 *  - Done, the game started again: the beam is 3 m up as it was left.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/collision.h"
#include "editor/tools/object.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "physics/collision.h"
#include "sim/roadevents.h"
#include "physics/vehicle/index.h"
#include "ui/editor/cards.h"
#include "ui/editor/shell.h"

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
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_collision_height_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  const auto forget = [] {
    plat::localStorage().removeItem(ed::SESSION_KEY);
    plat::localStorage().removeItem(ed::CARDS_KEY);
    patch::PatchStore store;
    while (!store.list.empty()) store.remove(store.list[0].id);
  };
  forget();
  plat::native::savedFiles.clear();

  double barX = 0, barY = 0, barZ = 0, roadYaw = 0, atX = 0, atY = 0, atZ = 0;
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
    SceneryCollider& collider = *game.collider;
    const double carHigh = collider.bodyHeight;

    if (run == 1) {
      for (int i = 0; i < 120; i++) picture();
      CHECK(!collider.blocked(atX, atY, atZ, roadYaw, 0) && !collider.circleBlocked(barX, barY, barZ, 0.3), "started again: the beam is 3 m up – the car and a walker pass under it");
      collider.bodyHeight = 3.6;
      CHECK(collider.blocked(atX, atY, atZ, roadYaw, 0), "started again: a lorry does not");
      collider.bodyHeight = carHigh;
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "nothing of the patch is lost");
      break;
    }

    game.settings.editorSave = "device";
    game.vehicle->getModelPosition(game.mpos.data());
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];
    CHECK(carHigh > 1 && carHigh < 2.5, "the car is %.1f m high for the collider", carHigh);
    game.enterEditor(carX, carY, carZ);
    CHECK(game.state == "edit" && game.editor, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 6000 && !game.app.tiles->settled(); i++) picture();
    for (int i = 0; i < 60; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    const ed::PickWorld w = ed.world();
    const auto pressed = [&](const char* act) {
      for (const dom::El& b : shell.inspector.querySelectorAll(".ed-btn"))
        if (b.dataset("act") == act) {
          b.click();
          return true;
        }
      return false;
    };

    // --- a post near the car: its sheet says how it collides; "Edit collision" ---
    {
      std::optional<ed::Thing> post;
      for (ed::Thing& t : ed::thingsNear(w, {}, carX, carZ, 300, 400))
        if (!post && (t.kind == "sign" || (t.kind == "object" && t.label == "lamp")) && t.editable() && collider.circleBlocked(t.x, t.y, t.z, 0.2)) post = t;
      CHECK(post.has_value(), "a post near the car that is in the way");
      if (!post) return 1;
      std::printf("the post: a %s at %.1f, %.1f\n", post->kind.c_str(), post->x, post->z);
      CHECK(!ed.layerShown("collision"), "the Collision layer is off");
      ed.select(post);
      shell.refresh();
      const dom::El is = shell.inspector.querySelector(".ed-coll-is");
      CHECK(is && is.dataset("shape") == "cyl", "its sheet says how it collides – with the layer off: %s", is ? is.textContent().c_str() : "-");
      const dom::El card = shell.cards.querySelector(".ed-card");
      CHECK(card && card.dataset("card") == "thing", "the first thing selected: the card that says where its collision is");
      const size_t steps = ed.session.steps.size();
      CHECK(pressed("collEdit"), "\"Edit collision\" is in its sheet");
      for (int i = 0; i < 5; i++) picture();
      CHECK(ed.session.steps.size() == steps + 1 && ed.selected && ed.selected->kind == "collider" && ed.layerShown("collision"), "one step: a shape of its own in hand, the layer on");
      const std::optional<ed::Thing> nowPost = ed::findThing(post->ref, w);
      CHECK(nowPost && !ed::hasCollision(w, *nowPost) && ed::shapesOf(w, *nowPost).size() == 1, "the post's own collision is off: one obstacle, its shape");
      CHECK(collider.circleBlocked(post->x, post->y, post->z, 0.2), "the game's collider: still in the way there");
      const double beside = 1.0;
      CHECK(!collider.circleBlocked(post->x + beside, post->y, post->z, 0.2), "a metre beside it nothing yet");
      // made a box 2.5 m across by its sheet's rows
      if (ed.selected) {
        Json v = Json::makeObject();
        v.set("shape", Json("box"));
        v.set("yaw", Json(0));
        v.set("w", Json(2.5));
        v.set("l", Json(2.5));
        CHECK(ed::changeShape(ed, *ed.selected, v), "its shape made a box of 2.5 m");
        for (int i = 0; i < 5; i++) picture();
        CHECK(collider.circleBlocked(post->x + beside, post->y, post->z, 0.3), "the game's collider follows: in the way a metre beside the post");
        CHECK(ed.undo() && ed.undo(), "both undone");
        for (int i = 0; i < 5; i++) picture();
        CHECK(collider.circleBlocked(post->x, post->y, post->z, 0.2) && !collider.circleBlocked(post->x + beside, post->y, post->z, 0.2), "the post's own collision again");
      }
    }

    // --- a beam across the road: on the ground, then 3 m up ---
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
      atX = at.x;
      atY = at.y;
      atZ = at.z;
      roadYaw = std::atan2(-at.tx, -at.tz);
      patch::CollShape bar;
      bar.x = at.x;
      bar.z = at.z;
      bar.y = at.y;
      bar.yaw = std::atan2(-at.tz, at.tx);
      bar.l = std::max(3.0, hit.edge->width);
      bar.w = 0.4;
      bar.h = 0.5;
      CHECK(!collider.blocked(atX, atY, atZ, roadYaw, 0), "the road there is free");
      CHECK(ed::addShape(ed, bar) && ed.selected && ed.selected->kind == "collider", "a beam there, on the ground");
      for (int i = 0; i < 5; i++) picture();
      barX = ed.selected->x;
      barY = ed.selected->y;
      barZ = ed.selected->z;
      CHECK(collider.blocked(atX, atY, atZ, roadYaw, 0) && collider.circleBlocked(barX, barY, barZ, 0.3), "on the ground it stops the car and somebody on foot");
      const auto trafficSees = [&] {
        bool block = false;
        for (const auto& [key, boxes] : game.roadEvents->placed)
          for (const PlayerState& b : boxes) block = block || (std::hypot(b.x - barX, b.z - barZ) < 0.1 && b.parked);
        return block;
      };
      CHECK(trafficSees(), "the traffic goes round it");
      // its foot lifted by the sheet's row: twelve presses of a quarter / half metre → 3 m and more
      shell.refresh();
      for (int k = 0; k < 40; k++) {
        if (!ed.selected || ed.selected->record.at("up").asNum() >= 3) break;
        dom::El plus;
        for (const dom::El& r : shell.inspector.querySelectorAll(".ed-row"))
          if (r.dataset("key") == "up" && r.querySelectorAll(".ed-btn").size() == 2) plus = r.querySelectorAll(".ed-btn")[1];
        CHECK(plus, "the shape's sheet has the row \"Foot above the ground\"");
        if (!plus) break;
        plus.click();
        shell.refresh();
      }
      for (int i = 0; i < 5; i++) picture();
      const double up = ed.selected ? ed.selected->record.at("up").asNum() : 0;
      CHECK(up >= 3 && up <= 3.5, "its foot is %.2f m above the ground", up);
      CHECK(!collider.blocked(atX, atY, atZ, roadYaw, 0), "the car passes under it");
      CHECK(!collider.circleBlocked(barX, barY, barZ, 0.3), "somebody on foot too");
      collider.bodyHeight = 3.6;
      CHECK(collider.blocked(atX, atY, atZ, roadYaw, 0), "a lorry of 3.6 m does not");
      collider.bodyHeight = carHigh;
      CHECK(!trafficSees(), "the traffic goes under it");
    }

    // Done
    shell.doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive");
    for (int i = 0; i < 60; i++) picture();
    CHECK(!collider.blocked(atX, atY, atZ, roadYaw, 0), "in the drive: the car passes under the beam");
  }
  forget();
  if (failures) {
    std::printf("game_collision_height_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_collision_height_test: ok");
  return 0;
}
