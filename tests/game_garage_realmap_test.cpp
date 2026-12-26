// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A garage in the game on the real map (2.6, lane g – docs/EDITOR.md 5.8.2; editor/tools/garage.h,
 * game/game_openables.h): the editor opened before the car, a garage put down on the road ahead with its door
 * towards the car and "open" chosen: in the tile's list, drawn (its door shown open), in the collisions as walls with
 * an opening; "Done"; the patch baked and proven.  Back in the drive: before the door the tip line offers to shut
 * it; the car pushed forward a decimetre a picture (the game's own collision pushes it out of what it meets) ends
 * inside the garage – driven into.  A tap on the garage: the door is seen moving, then shut; the car pushed forward
 * again is stopped by the door.  The key opens it again.  Then the game started again: the garage is there from the
 * patch kept on the device, open as placed, and is driven into.
 * Playing together (2.6.x lane editor): the host of a session, the door opened, a player joins – the host sends the
 * world event "doors" naming it shut (placed open, shut by a script); heard by a newcomer the door moves as the host has it.
 *
 * The map is not part of the repository: without it (the original's public/map) the test is skipped.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

#include "editor/bake.h"
#include "net/multiplayer.h"
#include "net/online.h"
#include "editor/editor.h"
#include "editor/tools/garage.h"
#include "game/game.h"
#include "game/game_openables.h"
#include "patch/garage.h"
#include "patch/object3d.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "ui/hud.h"
#include "world/assets.h"
#include "spatial/grid.h"
#include "world/mapfiles.h"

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

/** the garage of a tile's list (null: none) */
const TileObject* garageIn(LoadedTile& t) {
  for (const TileObject& o : t.header.objects)
    if (o.k == "garage") return &o;
  return nullptr;
}

/** what is drawn for the first garage of a tile (null: nothing) */
std::shared_ptr<GarageModel> drawn(Game& game, const std::string& key) {
  if (!game.openables) return nullptr;
  const auto it = game.openables->shown.find(key);
  if (it == game.openables->shown.end()) return nullptr;
  for (const OpenablesState::Shown& s : it->second)
    if (s.garage) return s.garage;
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
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_garage_realmap_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::native::savedFiles.clear();

  const patch::GarageSpec spec;
  // the garage's middle, its turn, the way into it (a unit vector), the middle of its door
  double gx = 0, gy = 0, gz = 0, gyaw = 0, fx = 0, fz = 0, dx = 0, dz = 0;
  std::string key;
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
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2], carYaw = game.vehicle->yaw;

    // how far the car's middle is past the door's plane, into the garage (negative: before it)
    const auto into = [&] {
      game.vehicle->getModelPosition(game.mpos.data());
      return (game.mpos[0] - dx) * fx + (game.mpos[2] - dz) * fz;
    };
    // the car put five metres before the door, looking at it, at rest
    const auto before = [&] {
      // (it looks along the way in: a vehicle's forward is (−sin yaw, −cos yaw))
      game.vehicle->teleport(dx - fx * 5, gy, dz - fz * 5, std::atan2(-fx, -fz));
      for (int i = 0; i < 40; i++) picture();
      game.tipUntil = 0;
    };
    // the car pushed forward a decimetre a picture for eight metres: the game's collisions take it out of what it meets
    const auto push = [&] {
      for (int i = 0; i < 80; i++) {
        game.vehicle->translate(fx * 0.1, 0, fz * 0.1);
        picture();
      }
      for (int i = 0; i < 10; i++) picture();
      return into();
    };

    if (run == 0) {
      // --- a free stretch of the road ahead: the garage's place ---
      fx = -std::sin(carYaw);
      fz = -std::cos(carYaw);
      double ahead = 0;
      for (const double d : {16.0, 24.0, 32.0, 44.0, 60.0}) {
        bool free = true;
        for (double s = 3; s <= d + 5 && free; s += 0.5) free = !game.collider->blocked(carX + fx * s, carY, carZ + fz * s, carYaw, 0.6);
        if (free) {
          ahead = d;
          break;
        }
      }
      CHECK(ahead > 0, "a free stretch ahead of the car");
      if (ahead <= 0) return 1;
      gx = std::round((carX + fx * ahead) * 100) / 100;
      gz = std::round((carZ + fz * ahead) * 100) / 100;
      // (its doors look back at the car: a thing looks along −z of its own, turned by its yaw)
      gyaw = carYaw + 3.14159265358979323846;
      key = tileKey(gridIndex(gx, TILE), gridIndex(gz, TILE));
      game.enterEditor(gx, carY, gz);
      CHECK(game.state == "edit" && game.editor, "the editor is open");
      if (game.state != "edit") return 1;
      for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(key) && game.app.tiles->settled()); i++) picture();
      for (int i = 0; i < 60; i++) picture();
      ed::Editor& ed = *game.editor;
      CHECK(ed::placeGarage(ed, spec, true, gx, gz, gyaw) && ed.selected && ed::garageThing(*ed.selected) && ed::garageOpen(*ed.selected), "a garage put down %.0f m ahead, open", ahead);
      for (int i = 0; i < 30; i++) picture();
    }
    // (the second start: the car is put before the garage – wherever the game began, the garage's tile comes)
    if (run == 1) game.vehicle->teleport(dx - fx * 5, gy, dz - fz * 5, std::atan2(-fx, -fz));
    for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(key) && game.app.tiles->settled()); i++) picture();
    CHECK(game.app.tiles->tiles.count(key), "the garage's tile is loaded");
    if (!game.app.tiles->tiles.count(key)) return 1;
    for (int i = 0; i < 120; i++) picture();
    LoadedTile& tile = *game.app.tiles->tiles.at(key);
    const TileObject* g = garageIn(tile);
    CHECK(g && g->op && g->op->open && g->op->k == "up", "in the tile's list: a garage, open at the start");
    if (!g) return 1;
    if (run == 0) {
      gy = objectY(*g);
      const patch::Vec3 door = patch::objectPoint(*g, {0, 0, patch::garageFrontZ(spec)});
      dx = door[0];
      dz = door[2];
      // (the way in: from the door to the garage's middle)
      const double len = std::hypot(g->x - dx, g->z - dz);
      fx = (g->x - dx) / len;
      fz = (g->z - dz) / len;
      std::printf("the garage at %.2f, %.2f, %.2f; its door at %.2f, %.2f; in along %.2f, %.2f\n", g->x, gy, g->z, dx, dz, fx, fz);
    } else {
      CHECK(std::abs(g->x - gx) < 0.011 && std::abs(g->z - gz) < 0.011, "started again: the garage where it was put (%.2f, %.2f)", g->x, g->z);
    }
    // drawn, its door open
    const std::shared_ptr<GarageModel> model = drawn(game, key);
    CHECK(model && model->doors() == 1 && model->root->parent && model->shown(0) == 1, "drawn in the tile's picture, its door open");
    if (!model) return 1;
    // in the collisions: walls with an opening
    const double side = spec.w / 2 + patch::GARAGE_WALL / 2;
    CHECK(game.collider->circleBlocked(g->x - fz * side, gy, g->z + fx * side, 0.3) && game.collider->circleBlocked(g->x + fz * side, gy, g->z - fx * side, 0.3), "its side walls stop who walks into them");
    CHECK(!game.collider->circleBlocked(dx, gy, dz, 0.3) && !game.collider->circleBlocked(g->x, gy, g->z, 0.3), "its doorway and its inside are free");

    if (run == 0) {
      ed::Editor& ed = *game.editor;
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
      // --- Done; the bake ---
      const std::optional<ed::Finished> f = ed.finish("garage", true);
      CHECK(f && f->saved && f->doc, "Done");
      if (f && f->doc) {
        std::printf("the bake …\n");
        std::shared_ptr<MapFiles> files = diskFiles(mapDir);
        std::vector<std::shared_ptr<const patch::PatchDoc>> patches{f->doc};
        ed::BakeOptions options;
        options.n = 1;
        const ed::BakeResult r = plat::native::wait(ed::bake(files, patches, options));
        CHECK(r.ok, "baked (%s)", r.error.c_str());
        for (const ed::BakeOp& op : r.left) std::printf("  left op %zu %s: %s\n", op.op, op.what.c_str(), op.why.c_str());
        CHECK(r.ok && r.left.empty(), "the garage baked (%zu operations left)", r.left.size());
        size_t shots = 0;
        const std::string diff = plat::native::wait(ed::proveBake(files, patches, r, &shots));
        CHECK(diff.empty() && shots > 0, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
      }
      game.leaveEditor("");
      for (int i = 0; i < 30; i++) picture();
      CHECK(game.state == "drive", "back in the drive (state %s)", game.state.c_str());
    }

    // --- the drive: before the door ---
    before();
    {
      HudState hs;
      openablesHud(game, hs, false);
      CHECK(hs.tip.find("Shut the garage door") != std::string::npos && hs.tipAction == "Period", "before the open door the tip line offers to shut it (\"%s\")", hs.tip.c_str());
    }
    // driven into
    const double in = push();
    CHECK(in > 1.0 && in < spec.d, "placed open: driven into (the car's middle %.2f m past the door)", in);
    CHECK(model->shown(0) == 1, "the door stayed open");

    if (run == 0) {
      // --- a tap on the garage: the door is seen moving, then shut ---
      before();
      const Vector3 edge0 = model->doorEdge(0);
      // (a ray from the driver's height at the door: at the lintel above the opening – any part of a garage means its door)
      const double ox = dx - fx * 5, oz = dz - fz * 5, oy = gy + 1.2, ty = gy + spec.dh + 0.2;
      CHECK(openablesTap(game, ox, oy, oz, dx - ox, ty - oy, dz - oz), "a tap on the garage is taken");
      for (int i = 0; i < 20; i++) picture();
      const double part = model->shown(0);
      const Vector3 edge1 = model->doorEdge(0);
      CHECK(part > 0.02 && part < 0.98, "a third of a second on: the door is on its way (%.2f)", part);
      CHECK(edge1.y < edge0.y - 0.05, "… seen moving: its edge came down from %.2f to %.2f", edge0.y, edge1.y);
      for (int i = 0; i < 20; i++) picture();
      CHECK(model->shown(0) < part - 0.02, "… and goes on (%.2f)", model->shown(0));
      for (int i = 0; i < 240; i++) picture();
      CHECK(model->shown(0) == 0 && std::abs(model->doorEdge(0).y - gy) < 0.1, "shut: its edge is at the ground (%.2f)", model->doorEdge(0).y);
      CHECK(game.collider->circleBlocked(dx + fx * 0.1, gy, dz + fz * 0.1, 0.3), "nobody walks through it now");
      {
        HudState hs;
        game.tipUntil = 0;
        openablesHud(game, hs, true);
        CHECK(hs.tip.find("Open the garage door") != std::string::npos, "the tip line offers to open it (\"%s\")", hs.tip.c_str());
      }
      // --- the car is stopped by the door ---
      const double stopped = push();
      CHECK(stopped < -1.2, "tapped shut: the car is stopped by the door (its middle %.2f m before it)", -stopped);
      CHECK(stopped > -4.9, "… which it reached (%.2f)", stopped);
      // --- the key opens it again ---
      before();
      CHECK(openablesKey(game), "the key before the door is taken");
      for (int i = 0; i < 20; i++) picture();
      CHECK(model->shown(0) > 0.02 && model->shown(0) < 0.98, "it opens (%.2f)", model->shown(0));
      for (int i = 0; i < 240; i++) picture();
      CHECK(model->shown(0) == 1 && game.openables->all.log.size() == 2, "open again; two things noted for a replay (%zu)", game.openables->all.log.size());
      const double again = push();
      CHECK(again > 1.0, "and driven into again (%.2f)", again);
      // (far from any door the key is not taken)
      game.vehicle->teleport(carX, carY, carZ, carYaw);
      for (int i = 0; i < 20; i++) picture();
      if (std::hypot(carX - dx, carZ - dz) > 10) CHECK(!openablesKey(game), "far from the door the key is not the garage's");
      // (for a scene's script: the door nearest a place)
      CHECK(openablesToggleAt(game, dx, dz, false) && !game.openables->all.list.empty() && !openablesToggleAt(game, dx + 500, dz, false), "a script shuts the door at a place");
      for (int i = 0; i < 240; i++) picture();
      CHECK(model->shown(0) == 0, "shut by the script");

      // --- 2.6.x lane editor: a player who joins later is told the doors' state ---
      {
        // (placed open, shut by the script: it differs from its record – what a newcomer must be told)
        const std::string id = game.openables->all.list[0].id;
        struct Sock : net::SocketLike {
          int state = 0;
          std::vector<std::string> sent;
          int readyState() const override { return state; }
          void send(const std::string& d) override { sent.push_back(d); }
          void close(int, const std::string&) override { state = 3; }
        };
        std::shared_ptr<Sock> sock;
        net::SessionOptions o;
        o.url = "ws://test";
        o.code = "ABCDEF";
        o.socket = [&](const std::string&) {
          sock = std::make_shared<Sock>();
          return sock;
        };
        o.now = [] { return 0.0; };
        o.later = [](std::function<void()>, double) {};
        net::Online* on = game.online.get();
        CHECK(on && on->onJoin, "the game listens for players who join");
        o.events.line = [on](const net::ChatLine& l) {
          if (l.system && l.text == "join" && on->onJoin) on->onJoin(l.id);
        };
        on->session = std::make_unique<net::MultiplayerSession>(o);
        sock->state = 1;
        if (sock->onopen) sock->onopen();
        sock->onmessage(R"({"t":"hello","you":"p1","host":"p1","map":"","players":[{"id":"p1","name":"Host"}]})");
        sock->sent.clear();
        sock->onmessage(R"({"t":"join","player":{"id":"p2","name":"Late"}})");
        bool told = false;
        for (const std::string& m : sock->sent) told = told || (m.find("\"doors\"") != std::string::npos && m.find(id) != std::string::npos && m.find("false") != std::string::npos);
        CHECK(told, "a player joined: the host sends the doors' state, this door shut (%zu messages)", sock->sent.size());
        // the newcomer's side: the host's list heard – the door moves as the host has it
        Json pair = Json::makeArray();
        pair.push(Json(id));
        pair.push(Json(true));
        Json list = Json::makeArray();
        list.push(std::move(pair));
        Json data = Json::makeObject();
        data.set("list", std::move(list));
        CHECK(openablesHeard(game, DOORS_EVENT, data) && game.openables->all.list[0].open, "the doors' state heard (a newcomer's side): open as that host has it");
        for (int i = 0; i < 240; i++) picture();
        CHECK(model->shown(0) == 1, "… and seen open");
        on->session.reset();
      }
      // --- 2.6.x lane editor: end ---
    }
  }
  if (failures) {
    std::printf("game_garage_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_garage_realmap_test: ok");
  return 0;
}
