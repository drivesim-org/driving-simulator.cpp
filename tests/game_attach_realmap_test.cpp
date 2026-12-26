// SPDX-License-Identifier: AGPL-3.0-only
/**
 * "Attach to" in the game on the real map (2.6, lane p – docs/EDITOR.md 5.8.1; editor/tools/attach.h): the editor
 * opened at the car's place, the crate of tests/fixtures/assets (own work, CC0) kept in the library as the "window";
 * a house of the map found, and the model put onto one of its walls at the second storey by the library's "Put
 * down" with a tap on the wall (one step): in the tile's list with its anchor, drawn up there with its back on the
 * wall, in the collisions at its height (in the way of who would stand before it up there, not of who walks below);
 * nudged a centimetre along the wall by a typed value; the house moved – the model goes with it – and undone;
 * "Done"; the patch baked (editor/bake.h – what tools/dev/fs_bake does) and proven: the map with the part is the map
 * with the patch.  Then the game started again: the model where it was, drawn and colliding.
 *
 * The map is not part of the repository: without it (the original's public/map) the test is skipped.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "core/geom.h"
#include "editor/bake.h"
#include "editor/editor.h"
#include "editor/tools/asset.h"
#include "editor/tools/assist.h"
#include "editor/tools/attach.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/place3d.h"
#include "game/game.h"
#include "patch/assets.h"
#include "patch/object3d.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "ui/editor/shell.h"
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

Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/** the things drawn with a model in a tile's picture */
std::vector<ObjectPtr> drawnModels(LoadedTile& t) {
  std::vector<ObjectPtr> out;
  std::function<void(const ObjectPtr&)> walk = [&](const ObjectPtr& o) {
    if (o->name == "objects:model") {
      out.push_back(o);
      return;
    }
    for (const ObjectPtr& c : o->children) walk(c);
  };
  walk(t.group);
  return out;
}

/** the model of that asset that is fixed to a wall, in a tile's list (null: none) */
const TileObject* onWall(LoadedTile& t, const std::string& id) {
  for (const TileObject& o : t.header.objects)
    if (o.k == "model" && o.a.value_or("") == id && o.on && o.on->k == "wall") return &o;
  return nullptr;
}

bool near(double a, double b, double eps = 0.03) { return std::abs(a - b) <= eps; }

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
  if (!plat::gl::createContext("game_attach_realmap_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::native::savedFiles.clear();

  std::string tileKeyOf, crate;
  // where the model hangs: its origin, the middle of its box, the way the wall looks, the wall's foot
  double ox = 0, oy = 0, oz = 0, bx = 0, by = 0, bz = 0, nx = 0, nz = 0, foot = 0, depthOut = 0;
  const std::string mapFolder = mapDir;
  for (int run = 0; run < 2 && !failures; run++) {
    // (the second start has nothing of the assets in memory: what it has comes from the device)
    if (run == 1) patch::Assets::get().clear();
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
    if (run == 0) tileKeyOf = tileKey(gridIndex(carX, TILE), gridIndex(carZ, TILE));
    const size_t bar = tileKeyOf.find('_');
    const double tx = gridStart(std::atoi(tileKeyOf.substr(0, bar).c_str()), TILE) + TILE / 2, tz = gridStart(std::atoi(tileKeyOf.substr(bar + 1).c_str()), TILE) + TILE / 2;
    game.enterEditor(tx, carY, tz);
    CHECK(game.state == "edit" && game.editor, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(tileKeyOf) && game.app.tiles->settled()); i++) picture();
    for (int i = 0; i < 120; i++) picture();
    const auto found = game.app.tiles->tiles.find(tileKeyOf);
    CHECK(found != game.app.tiles->tiles.end(), "the car's tile is loaded");
    if (found == game.app.tiles->tiles.end()) return 1;
    LoadedTile& tile = *found->second;
    ed::Editor& ed = *game.editor;
    std::printf("run %d: the editor open at %s\n", run, tileKeyOf.c_str());

    // (a model before the wall stands in the way of who stands before it at its height – 30 cm of somebody, 20 cm before its front)
    const auto blockedAt = [&](double y) { return game.collider->circleBlocked(bx + nx * (depthOut + 0.2), y, bz + nz * (depthOut + 0.2), 0.3); };
    if (run == 0) {
      // --- the library: the crate kept, as the model to hang up ---
      const Bytes glb = read("tests/fixtures/assets/crate.glb");
      const ed::Imported im = ed::importModel("crate.glb", glb, true);
      CHECK(im.ok(), "the model read");
      patch::AssetMeta m = im.meta;
      m.licence.spdx = "CC0-1.0";
      m.licence.own = true;
      m.licence.author = "tests";
      const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(m, glb, true);
      CHECK(kept.has_value(), "kept");
      if (!kept) return 1;
      crate = kept->id;
      const double deep = kept->box[5] - kept->box[2], high = kept->box[4] - kept->box[1];
      // --- a house of the map with a wall long and high enough, free before it up there and below ---
      const ed::PickWorld w = ed.world();
      std::optional<ed::WallHit> wall;
      for (size_t i = 0; i < ed::buildingCount(tile) && !wall; i++) {
        const std::vector<double> ring = ed::plainRing(ed::buildingRing(tile, i));
        if (ring.size() != 8 || std::abs(ringArea(ring)) < 60) continue;
        double cx = 0, cz = 0;
        for (size_t c = 0; c < 8; c += 2) {
          cx += ring[c] / 4;
          cz += ring[c + 1] / 4;
        }
        const double y = game.app.tiles->heightAt(cx, cz);
        const std::optional<ed::Thing> met = ed::pickThing(Vector3(cx, y + 200, cz), Vector3(0, -1, 0), w);
        if (!met || met->kind != "building" || !met->editable()) continue;
        for (int k = 0; k < 4 && !wall; k++) {
          // the second storey: its sill, 2.9 m + 0.9 m above the wall's foot; the middle of the wall
          std::optional<ed::WallHit> at = ed::wallPlace(w, met->ref, k, 0, 3.8);
          if (!at || at->len < 4 || at->height < 3.8 + high + 0.3) continue;
          at = ed::wallPlace(w, met->ref, k, at->len / 2, 3.8);
          if (!at) continue;
          bx = at->x;
          bz = at->z;
          nx = at->nx;
          nz = at->nz;
          depthOut = deep;
          // (nothing else stands before that wall: the ground before it is free, and so is the air up there)
          if (blockedAt(at->foot) || blockedAt(at->foot + 3.8) || game.collider->circleBlocked(bx + nx * 3, at->foot, bz + nz * 3, 0.3)) continue;
          // (and a ray from 12 m before it meets this wall, not a tree's crown or another house)
          const std::optional<ed::WallHit> seen = ed::pickWall(Vector3(at->x + nx * 12, at->foot + 3.8 + high / 2, at->z + nz * 12), Vector3(-nx, 0, -nz), w);
          if (!seen || seen->wall != at->wall || !patch::sameThing(seen->building.ref, at->building.ref)) continue;
          wall = at;
        }
      }
      CHECK(wall.has_value(), "a house with a free wall of two storeys in the car's tile");
      if (!wall) return 1;
      foot = wall->foot;
      std::printf("the wall: %d of the house at %.1f, %.1f – %.1f m long, %.1f m high, looking %.2f, %.2f\n", wall->wall, wall->building.x, wall->building.z, wall->len, wall->height, nx, nz);
      // --- the library's "Put down", and a tap on the wall at that place: a ray from 12 m before the wall ---
      {
        // (the middle of the model goes where the ray meets the wall: half its height above the sill)
        const double hy = wall->foot + 3.8 + high / 2;
        const std::optional<ed::WallHit> met = ed::pickWall(Vector3(wall->x + nx * 12, hy, wall->z + nz * 12), Vector3(-nx, 0, -nz), w);
        CHECK(met && met->wall == wall->wall && near(met->u, wall->u, 0.3) && near(met->v, 3.8 + high / 2, 0.3), "the ray meets that wall there (%d, %.2f along, %.2f up)", met ? met->wall : -1, met ? met->u : 0,
              met ? met->v : 0);
        if (!met) return 1;
        const size_t before = ed.session.cursor;
        CHECK(ed::placeOnWall(ed, crate, *met) && ed.session.cursor == before + 1, "put onto the wall: one step");
      }
      for (int i = 0; i < 30; i++) picture();
      const TileObject* o = onWall(tile, crate);
      CHECK(o != nullptr, "in the tile's list, with its anchor");
      if (!o) return 1;
      CHECK(o->on->w == wall->wall && near(o->on->v, 3.8, 0.31) && near(o->on->d, 0), "on that wall at the second storey: %.2f m up", o->on->v);
      const patch::ObjectBox box = patch::objectBox(*o);
      CHECK(near(box.lo(), foot + o->on->v) && near(box.hi(), foot + o->on->v + high), "its foot %.2f m above the wall's foot (%.2f … %.2f, the foot at %.2f)", o->on->v, box.lo(), box.hi(), foot);
      // its back lies on the wall: the middle of its box is half its depth before the wall's plane
      const double before = (box.c[0] - wall->ax) * nx + (box.c[2] - wall->az) * nz;
      CHECK(near(before, deep / 2), "flush on the wall: its middle %.3f m before it (half its depth: %.3f)", before, deep / 2);
      ox = o->x;
      oy = objectY(*o);
      oz = o->z;
      bx = box.c[0] - nx * deep / 2;
      bz = box.c[2] - nz * deep / 2;
      by = box.lo();
      // drawn there
      {
        const std::vector<ObjectPtr> drawn = drawnModels(tile);
        CHECK(drawn.size() == 1, "one model drawn (%zu)", drawn.size());
        if (drawn.size() == 1) {
          Vector3 front(0, 0, 1);
          front.applyQuaternion(drawn[0]->quaternion);
          CHECK(near(drawn[0]->position.x, ox) && near(drawn[0]->position.y, oy) && near(drawn[0]->position.z, oz), "drawn at %.2f %.2f %.2f", drawn[0]->position.x, drawn[0]->position.y, drawn[0]->position.z);
          CHECK(near(front.x, nx, 0.01) && near(front.z, nz, 0.01), "looking out of the wall");
        }
      }
      // it collides up there, not below
      CHECK(blockedAt(by) && !blockedAt(foot), "in the way at its height (%.2f), not on the ground below (%.2f)", by, foot);
      // --- a centimetre along the wall, typed ---
      {
        const double u = o->on->u;
        CHECK(ed::setPlaceValue(ed, ed::PlaceFrame::Wall, 0, u + 0.01), "a centimetre along the wall");
        const TileObject* moved = onWall(tile, crate);
        CHECK(moved && near(moved->on->u, u + 0.01, 1e-6) && near(std::hypot(moved->x - ox, moved->z - oz), 0.01, 0.006), "moved by one centimetre (%.3f)", moved ? std::hypot(moved->x - ox, moved->z - oz) : 0);
        CHECK(ed.undo(), "and back");
      }
      // --- the house moved 2 m along its wall's normal: the model goes with it; undone ---
      {
        const ed::Thing model = *ed.selected;
        ed.select(ed::findThing(wall->building.ref, w));
        CHECK(ed.selected && ed.selected->kind == "building", "the house selected");
        const size_t cursor = ed.session.cursor;
        const bool moved = ed.selected && ed::moveBuilding(ed, nx * 2, nz * 2);
        if (moved) {
          for (int i = 0; i < 10; i++) picture();
          const TileObject* with = onWall(tile, crate);
          CHECK(ed.session.cursor == cursor + 1 && with && near((with->x - ox) * nx + (with->z - oz) * nz, 2, 0.05), "the model went with its house (%.2f m)", with ? (with->x - ox) * nx + (with->z - oz) * nz : 0);
          CHECK(ed.undo(), "undone");
          for (int i = 0; i < 10; i++) picture();
        } else {
          std::printf("(the house could not be moved there – a neighbour stands in the way: not tried)\n");
        }
        const TileObject* back = onWall(tile, crate);
        CHECK(back && near(back->x, ox, 0.011) && near(back->z, oz, 0.011), "the model on the wall where it was");
        ed.select(ed::findThing(model.ref, w));
      }
      for (int i = 0; i < 10; i++) picture();
      CHECK(blockedAt(by) && !blockedAt(foot), "still in the way up there only");
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
      // --- Done; the bake ---
      const std::optional<ed::Finished> f = ed.finish("attach", true);
      CHECK(f && f->saved && f->doc, "Done");
      if (f && f->doc) {
        std::printf("the bake …\n");
        std::shared_ptr<MapFiles> files = diskFiles(mapFolder);
        std::vector<std::shared_ptr<const patch::PatchDoc>> patches{f->doc};
        ed::BakeOptions options;
        options.n = 1;
        const ed::BakeResult r = plat::native::wait(ed::bake(files, patches, options));
        CHECK(r.ok, "baked (%s)", r.error.c_str());
        for (const ed::BakeOp& op : r.left) std::printf("  left op %zu %s: %s\n", op.op, op.what.c_str(), op.why.c_str());
        CHECK(r.ok && r.left.empty(), "the model on the wall baked (%zu operations left)", r.left.size());
        size_t shots = 0;
        const std::string diff = plat::native::wait(ed::proveBake(files, patches, r, &shots));
        CHECK(diff.empty() && shots > 0, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
      }
      std::printf("the model at %.2f, %.2f, %.2f on the wall\n", ox, oy, oz);
    } else {
      // --- the game started again: the library from the device, the patch kept there ---
      for (int i = 0; i < 120; i++) picture();
      const TileObject* o = onWall(tile, crate);
      CHECK(o && near(o->x, ox, 0.011) && near(o->z, oz, 0.011) && near(objectY(*o), oy, 0.011), "the model on the wall where it was");
      const std::vector<ObjectPtr> drawn = drawnModels(tile);
      CHECK(drawn.size() == 1 && near(drawn[0]->position.y, oy), "drawn up there (%zu)", drawn.size());
      CHECK(blockedAt(by) && !blockedAt(foot), "in the way at its height, not below");
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
    }
    game.leaveEditor("");
    for (int i = 0; i < 5; i++) picture();
  }
  if (failures) {
    std::printf("game_attach_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_attach_realmap_test: ok");
  return 0;
}
