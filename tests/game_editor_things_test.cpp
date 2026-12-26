// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor's things in the game (slice S3 – docs/EDITOR.md 4.4, 4.7, 4.8), on the real map:
 *
 *  - a tile with a fuel station survives being made anew (TileManager::retile announces it to
 *    Game::onTile, which runs the service stations' code again): the station's model is there
 *    again – once –, the roofs it cleared stay cleared, the building outlines it took out stay
 *    out, and every tree of the tile still has its own number;
 *  - a wood is planted into an area beside the station, a row of lamps along a line, a car is
 *    parked for good (and stands in the way), things are found by what they are, changed and
 *    deleted together;
 *  - "Done", and the game started again: the wood, the lamps and the car are there.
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
#include "editor/tools/baked.h"
#include "editor/tools/object.h"
#include "game/game.h"
#include "game/serviceworld.h"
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

size_t treesOf(LoadedTile& t) {
  const SectionArray* a = t.data.get("trees");
  return a ? a->f32.size() / 5 : 0;
}

size_t lampsOf(LoadedTile& t) {
  size_t n = 0;
  for (const TileObject& o : t.header.objects) n += o.k == "lamp" ? 1 : 0;
  return n;
}

/** how many corners of the tile's buildings' triangles (as drawn now) belong to triangles whose middle lies in an outline */
size_t bldgInside(LoadedTile& t, const std::vector<double>& ring) {
  size_t n = 0;
  for (const ObjectPtr& o : t.group->children)
    if (o->name == "bldg" && o->type == ObjectType::Mesh) {
      const Mesh& m = static_cast<Mesh&>(*o);
      if (!m.geometry || !m.geometry->index) continue;
      const AttrPtr pos = m.geometry->getAttribute("position");
      const AttrPtr index = m.geometry->index;
      for (size_t i = 0; i + 2 < index->count(); i += 3) {
        double x = 0, z = 0;
        for (size_t k = 0; k < 3; k++) {
          const size_t v = static_cast<size_t>(index->getX(i + k));
          x += t.header.cx + pos->getX(v) * POS_XZ_SCALE;
          z += t.header.cz + pos->getZ(v) * POS_XZ_SCALE;
        }
        if (pointInRing(x / 3, z / 3, ring)) n += 3;
      }
    }
  return n;
}

/** how many triangles the tile's buildings have now, how many outlines */
size_t bldgIndex(LoadedTile& t) {
  for (const ObjectPtr& o : t.group->children)
    if (o->name == "bldg" && o->type == ObjectType::Mesh) {
      const Mesh& m = static_cast<Mesh&>(*o);
      return m.geometry && m.geometry->index ? m.geometry->index->count() : 0;
    }
  return 0;
}

size_t outlines(LoadedTile& t) {
  const SectionArray* cnt = t.data.get("collCnt");
  return cnt ? cnt->u16.size() : 0;
}

/** every tree of the tile is found again by its own number, where it stands */
bool treesNumbered(LoadedTile& t, const ed::PickWorld& w) {
  const SectionArray* a = t.data.get("trees");
  const size_t n = a ? a->f32.size() / 5 : 0;
  if (t.data.treeIds.size() != n) return false;
  for (size_t i = 0; i < n; i += std::max<size_t>(1, n / 40)) {
    const ed::Thing tree = ed::treeThing(t, i, w.patches);
    const std::optional<ed::Thing> again = ed::findThing(tree.ref, w);
    if (!again || std::hypot(again->x - tree.x, again->z - tree.z) > 0.01) return false;
  }
  return true;
}

struct Made {
  std::string tile;
  size_t trees = 0, lamps = 0, cars = 0;
  /** the building deleted: its middle, a place on its first wall, and how many corners the tile's buildings have without it */
  double houseX = 0, houseZ = 0, wallX = 0, wallZ = 0;
  size_t bldg = 0, outlines = 0;
  double carX = 0, carZ = 0;
};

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
  if (!plat::gl::createContext("game_editor_things_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::native::savedFiles.clear();

  Made made;
  double siteX = 0, siteZ = 0;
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

    if (run == 0) {
      // the fuel station nearest to the car that the game draws
      double best = 1e18;
      for (const svc::ServiceSite& s : game.services->sites()) {
        if (s.k != "fuel" || s.canopies.empty()) continue;
        const double d = std::hypot(s.x - carX, s.z - carZ);
        if (d < best) {
          best = d;
          siteX = s.x;
          siteZ = s.z;
        }
      }
      CHECK(best < 1e17, "the map has a fuel station");
      if (best > 1e17) return 1;
      std::printf("the fuel station at %.0f, %.0f – %.0f m from the car\n", siteX, siteZ, best);
    }
    made.tile = tileKey(gridIndex(siteX, TILE), gridIndex(siteZ, TILE));
    // the editor looks at it: the world loads round the place
    game.enterEditor(siteX, carY, siteZ);
    CHECK(game.state == "edit" && game.editor, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(made.tile) && game.app.tiles->settled()); i++) picture();
    for (int i = 0; i < 120; i++) picture();
    const auto found = game.app.tiles->tiles.find(made.tile);
    CHECK(found != game.app.tiles->tiles.end(), "the station's tile is loaded");
    if (found == game.app.tiles->tiles.end()) return 1;
    LoadedTile& tile = *found->second;
    ed::Editor& ed = *game.editor;
    const ed::PickWorld w = ed.world();

    if (run == 1) {
      // --- the game started again ---
      CHECK(treesOf(tile) == made.trees && lampsOf(tile) == made.lamps && tile.data.parkedCars().size() == made.cars, "the wood, the lamps and the car are there: %zu trees, %zu lamps, %zu cars", treesOf(tile), lampsOf(tile),
            tile.data.parkedCars().size());
      CHECK(treesNumbered(tile, w), "every tree has its own number");
      {
        // the building deleted in the editor: not in the picture, not in the collisions – in a game that only loads the patch
        std::vector<float> pts;
        std::vector<uint16_t> cnt;
        std::vector<uint8_t> skip;
        CHECK(bldgIndex(tile) == made.bldg, "the deleted building is out of the picture (%zu corners, %zu when it was deleted)", bldgIndex(tile), made.bldg);
        CHECK(ed::bakedRings(*game.app.patches, tile, pts, cnt, skip) && cnt.size() == made.outlines - 1, "and its outline out of the collisions (%zu of %zu)", cnt.size(), made.outlines);
        const double y = game.app.tiles->heightAt(made.houseX, made.houseZ);
        std::printf("where it stood: its middle %s, its wall %s\n", game.collider->blocked(made.houseX, y, made.houseZ, 0) ? "is blocked" : "is free", game.collider->blocked(made.wallX, y, made.wallZ, 0) ? "is blocked" : "is free");
      }
      CHECK(game.collider->blocked(made.carX, game.app.tiles->heightAt(made.carX, made.carZ), made.carZ, 0), "the parked car stands in the way");
      std::printf("%s", game.app.patches->reportText().c_str());
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "nothing of the patch is lost");
      break;
    }

    // --- the station's tile made anew ---
    // (the stations and car washes of this tile that the game draws: the tile's models)
    size_t here = 0;
    for (const svc::ServiceSite& s : game.services->sites())
      if (tileKey(gridIndex(s.x, TILE), gridIndex(s.z, TILE)) == made.tile && (s.k == "fuel" ? !s.canopies.empty() : s.wash.has_value())) here++;
    const size_t views = game.services->group->children.size();
    const size_t triangles = bldgIndex(tile), rings = outlines(tile), trees = treesOf(tile);
    CHECK(views > 2, "the station's model is there (%zu parts)", views);
    CHECK(tile.base && treesNumbered(tile, w), "every tree of the tile has its own number (%zu trees, %zu numbers, %zu in the file)", trees, tile.data.treeIds.size(), tile.base ? tile.base->trees.size() / 5 : 0);
    std::printf("the tile %s: %zu trees (%zu in its file), %zu building corners in the picture, %zu outlines\n", made.tile.c_str(), trees, tile.base ? tile.base->trees.size() / 5 : 0, triangles, rings);
    CHECK(game.app.tiles->retile(made.tile), "made anew");
    CHECK(here >= 1 && game.services->group->children.size() == views - here, "the models of the tile's %zu stations went with it (%zu parts, %zu before)", here, game.services->group->children.size(), views);
    for (int i = 0; i < 30; i++) picture();
    CHECK(game.services->group->children.size() == views, "and are there again, each once (%zu parts, %zu before)", game.services->group->children.size(), views);
    CHECK(bldgIndex(tile) == triangles && outlines(tile) == rings && treesOf(tile) == trees, "the roofs it cleared, the outlines it took out and its trees are as before (%zu / %zu, %zu / %zu, %zu / %zu)", bldgIndex(tile), triangles,
          outlines(tile), rings, treesOf(tile), trees);
    CHECK(treesNumbered(tile, w), "every tree has its own number still");

    // --- a wood beside the station: where the tile has room (a square of 40 m that is all in the tile) ---
    const TileHeader& h = tile.header;
    const double wx = std::clamp(siteX + 60, h.cx - h.size / 2 + 5, h.cx + h.size / 2 - 45), wz = std::clamp(siteZ + 60, h.cz - h.size / 2 + 5, h.cz + h.size / 2 - 45);
    ed::TreeFill fill;
    fill.spacing = 4;
    fill.kinds = {0, 0, 1};
    fill.seed = 3;
    const int planted = ed::fillTrees(ed, {wx, wz, wx + 40, wz, wx + 40, wz + 40, wx, wz + 40}, fill);
    CHECK(planted > 10 && treesOf(tile) == trees + static_cast<size_t>(planted), "a wood of %d trees (not in the roads)", planted);
    for (int i = 0; i < 20; i++) picture();
    CHECK(game.services->group->children.size() == views && treesNumbered(tile, w), "the station is there, the trees have their numbers");
    {
      // found by what they are: the conifers of the wood – a metre higher, all of them
      ed::PickFilter onlyTrees;
      onlyTrees.signs = onlyTrees.objects = onlyTrees.cars = false;
      std::vector<ed::Thing> wood = ed::thingsInArea(w, onlyTrees, {wx, wz, wx + 40, wz, wx + 40, wz + 40, wx, wz + 40});
      CHECK(wood.size() >= static_cast<size_t>(planted), "the wood found by its outline: %zu", wood.size());
      const ed::Thing* conifer = nullptr;
      for (const ed::Thing& t : wood)
        if (!conifer && t.record.at("kind").number == 1 && !t.ref.p.empty()) conifer = &t;
      if (conifer) {
        std::vector<ed::Thing> like = ed::thingsLike(w, *conifer, 60);
        const double h0 = like[0].record.at("h").number;
        CHECK(like.size() > 1 && ed::setThings(ed, like, "h", Json(1), true), "the conifers within 60 m (%zu): a metre higher", like.size());
        const std::optional<ed::Thing> after = ed::findThing(like[0].ref, w);
        CHECK(after && after->record.at("h").number == h0 + 1, "they are");
      }
    }
    // --- a row of lamps, a car parked for good ---
    const size_t lamps = lampsOf(tile), cars = tile.data.parkedCars().size();
    Json lamp = Json::makeObject();
    lamp.set("k", Json("lamp"));
    CHECK(ed.add("object", wx - 3, wz, lamp) && ed::repeatAlong(ed, ed::chosen(ed), wx - 3, wz + 40, 10) == 4 && lampsOf(tile) == lamps + 5, "five lamps along the wood: %zu", lampsOf(tile) - lamps);
    made.carX = std::round((wx - 8) * 100) / 100;
    made.carZ = std::round((wz + 20) * 100) / 100;
    Json car = Json::makeObject();
    car.set("model", Json(3));
    car.set("colour", Json(8));
    CHECK(ed.add("parked", made.carX, made.carZ, car) && tile.data.parkedCars().size() == cars + 1 && ed.selected && ed.selected->kind == "parked", "a van parked for good");
    for (int i = 0; i < 20; i++) picture();
    CHECK(game.collider->blocked(made.carX, ed.selected->y, made.carZ, 0), "it stands in the way");
    {
      bool drawn = false;
      for (const ObjectPtr& part : tile.group->children)
        for (const ObjectPtr& sub : part->children) drawn = drawn || sub->name == "parkedCars";
      CHECK(drawn, "and is drawn");
    }
    // --- a building of the map: hidden for now, brought back, deleted ---
    {
      ed::Thing house;
      for (size_t i = 0; i < ed::buildingCount(tile) && !house.editable(); i++) {
        ed::Thing t = ed::buildingThing(tile, i, 0, 0, 0);
        // (a house of some size, away from the station and from the wood)
        if (t.editable() && t.ref.len > 30 && std::hypot(t.ref.at[0] - siteX, t.ref.at[1] - siteZ) > 80 && std::hypot(t.ref.at[0] - (wx + 20), t.ref.at[1] - (wz + 20)) > 60) house = t;
      }
      CHECK(house.editable(), "the tile has a building to take (%zu outlines)", ed::buildingCount(tile));
      if (house.editable()) {
        made.houseX = house.ref.at[0];
        made.houseZ = house.ref.at[1];
        const Json& ring = house.record.at("p");
        made.wallX = (ring.array[0].number + ring.array[2].number) / 2;
        made.wallZ = (ring.array[1].number + ring.array[3].number) / 2;
        made.outlines = ed::buildingCount(tile);
        const double y = game.app.tiles->heightAt(made.houseX, made.houseZ);
        const size_t whole = bldgIndex(tile);
        std::vector<double> outline;
        for (const Json& v : ring.array) outline.push_back(v.number);
        size_t holding = 0;
        for (size_t i = 0; i < ed::buildingCount(tile); i++) holding += pointInRing(made.houseX, made.houseZ, ed::buildingRing(tile, i)) ? 1 : 0;
        // (somebody on foot in the middle of each of its walls: in the way while the wall stands)
        const auto wallsInTheWay = [&] {
          size_t n = 0;
          for (size_t i = 0; i + 1 < outline.size(); i += 2) {
            const size_t j = (i + 2) % outline.size();
            n += game.collider->circleBlocked((outline[i] + outline[j]) / 2, y, (outline[i + 1] + outline[j + 1]) / 2, 0.3) ? 1 : 0;
          }
          return n;
        };
        const size_t wallsBefore = wallsInTheWay();
        std::printf("the building: %zu corners of triangles lie in its outline of %zu points; %zu outlines hold its middle; on foot its middle is %s\n", bldgInside(tile, outline), outline.size() / 2, holding,
                    game.collider->circleBlocked(made.houseX, y, made.houseZ, 0.3) ? "blocked" : "free");
        const bool middle = game.collider->blocked(made.houseX, y, made.houseZ, 0), wall = game.collider->blocked(made.wallX, y, made.wallZ, 0);
        // a ray from above its middle meets it
        const std::optional<ed::Thing> met = ed::pickThing(Vector3(made.houseX, y + 200, made.houseZ), Vector3(0, -1, 0), w);
        CHECK(met && met->kind == "building" && met->editable(), "a tap on it: a building that can be taken away (%s)", met ? met->kind.c_str() : "nothing");
        // the screen: selected, its inspector has "Hide for now" and "Delete" – the first pressed
        ed.select(met);
        game.editorShell->refresh();
        dom::El hide;
        for (const dom::El& b : game.editorShell->inspector.querySelectorAll(".ed-baked .ed-btn"))
          if (b.dataset("act") == "hideBaked") hide = b;
        CHECK(hide && game.editorShell->inspector.querySelectorAll(".ed-baked .ed-btn").size() == 2, "the building's inspector: hide for now, delete");
        if (hide) hide.click();
        else ed::hideThings(ed, {house});
        CHECK(bldgIndex(tile) < whole && !ed.selected, "hidden: %zu of its corners are out of the picture", whole - bldgIndex(tile));
        const size_t without = bldgIndex(tile);
        const std::optional<ed::Thing> now = ed::pickThing(Vector3(made.houseX, y + 200, made.houseZ), Vector3(0, -1, 0), w);
        CHECK(now && now->kind != "building", "a tap there meets what lies under it (%s)", now ? now->kind.c_str() : "nothing");
        CHECK(ed::showHidden(ed, ed::hiddenThings(ed)) == 1 && bldgIndex(tile) == whole, "brought back from the list of the hidden");
        CHECK(ed::removeThings(ed, {house}) && bldgIndex(tile) == without, "deleted");
        for (int i = 0; i < 20; i++) picture();
        made.bldg = bldgIndex(tile);
        CHECK(made.bldg == without && game.services->group->children.size() == views, "the tile told anew: the house stays out, the station is there");
        const bool middleNow = game.collider->blocked(made.houseX, y, made.houseZ, 0), wallNow = game.collider->blocked(made.wallX, y, made.wallZ, 0);
        std::printf("afterwards %zu corners lie in its outline; on foot its middle is %s\n", bldgInside(tile, outline), game.collider->circleBlocked(made.houseX, y, made.houseZ, 0.3) ? "blocked" : "free");
        std::printf("the building at %.0f, %.0f (girth %.0f m): %zu corners out; its middle was %s, is %s; its wall was %s, is %s\n", made.houseX, made.houseZ, house.ref.len, whole - without, middle ? "blocked" : "free",
                    middleNow ? "blocked" : "free", wall ? "blocked" : "free", wallNow ? "blocked" : "free");
        const size_t wallsNow = wallsInTheWay();
        // (a wall it shares with a neighbour still stands – the neighbour's)
        CHECK(wallsBefore > 0 && wallsNow < wallsBefore, "its walls stood in the way (%zu of %zu), fewer do now (%zu)", wallsBefore, outline.size() / 2, wallsNow);
      }
    }
    made.trees = treesOf(tile);
    made.lamps = lampsOf(tile);
    made.cars = tile.data.parkedCars().size();
    CHECK(game.services->group->children.size() == views, "the station is there after it all");

    // --- Done ---
    game.editorShell->doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelectorAll(".ed-btn")[1].click();
    CHECK(game.state == "drive" && game.patchStore && game.patchStore->list.size() == 1, "saved: the drive goes on");
    for (int i = 0; i < 60; i++) picture();
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  {
    patch::PatchStore store;
    while (!store.list.empty()) store.remove(store.list[0].id);
  }
  if (failures) {
    std::printf("game_editor_things_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_editor_things_test: ok");
  return 0;
}
