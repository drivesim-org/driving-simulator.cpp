// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0 (lane b, the user's requests 7, 10 and 11) on the real map: the editor opened at the car's place, a house of
 * the map with a pitched roof standing alone selected.  Its inspector opens with "Add to this house"; "Door" pressed
 * and the ground beside its longest wall tapped – a door there, and **the house's roof stays as it was measured**
 * (every triangle of the roof the tile has of it is drawn where it was; the house is not made anew).  In the wall
 * view "Ground floor" and "Brick": the wall is cut, brick below, render above, the gable band of its own.  A picture
 * on the roof: the roof's triangles that face up are drawn once, with the picture – none of them is left in the stock
 * mesh.  The tile baked: the picture's triangles in the tile's file, the house's own out of its buildings.  "Done";
 * then in play, and in the game started again: the same house, nothing orphaned.
 *
 * The map is not part of the repository: without it (the original's public/map) the test is skipped.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>

#include "core/geom.h"
#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/bake.h"
#include "editor/tools/asset.h"
#include "editor/tools/building_keep.h"
#include "editor/tools/facade.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "patch/assets.h"
#include "ui/editor/assets.h"
#include "ui/editor/library.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
#include "world/tilefmt.h"
#include "spatial/grid.h"

#include "ui/editor/building.h"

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

struct Roof {
  /** the roof's triangles by their middles (to 2 cm): how many at each */
  std::map<std::array<long, 3>, int> at;
  size_t n = 0;
};

std::array<long, 3> placeOf(double x, double y, double z) { return {std::lround(x * 50), std::lround(y * 50), std::lround(z * 50)}; }

/** the roof's triangles of a building as the tile has them (its measured roof) */
Roof measuredRoof(const ed::BakedHouse& h) {
  Roof r;
  for (size_t i = 0; i + 2 < h.idx.size(); i += 3) {
    if (static_cast<int>(h.a8[h.idx[i] * 4]) % 16 < 8) continue;
    double x = 0, y = 0, z = 0;
    for (size_t k = 0; k < 3; k++) {
      x += h.pos[h.idx[i + k] * 3] / 3;
      y += h.pos[h.idx[i + k] * 3 + 1] / 3;
      z += h.pos[h.idx[i + k] * 3 + 2] / 3;
    }
    r.at[placeOf(x, y, z)]++;
    r.n++;
  }
  return r;
}

struct Drawn {
  size_t stock = 0, brick = 0, roofStock = 0, skin = 0, detail = 0;
  Roof roof;
};

/** what is drawn of the buildings made anew in a tile: the stock mesh's triangles (and those of facing brick, of roof facing up), the picture's, the details' */
Drawn drawn(LoadedTile& t, const std::string& picture) {
  Drawn d;
  const TileHeader& h = t.header;
  for (const auto& o : t.overlays) {
    if (!o.second || !o.second->geometry || !o.second->geometry->index) continue;
    const BufferAttribute& p = *o.second->geometry->position();
    const BufferAttribute& ix = *o.second->geometry->index;
    if (o.first == "fdet") d.detail = ix.count() / 3;
    const bool skin = o.first == "skin:" + picture;
    if (o.first != "bldg" && !skin) continue;
    const AttrPtr st = o.second->geometry->getAttribute("astyle");
    for (size_t i = 0; i + 2 < ix.length(); i += 3) {
      const size_t a = static_cast<size_t>(ix.at(i)), b = static_cast<size_t>(ix.at(i + 1)), c = static_cast<size_t>(ix.at(i + 2));
      const auto at = [&](size_t v, size_t k) { return (k == 1 ? h.yBase : k == 0 ? h.cx : h.cz) + p.at(v * 3 + k) * (k == 1 ? POS_Y_SCALE : POS_XZ_SCALE); };
      const double x = (at(a, 0) + at(b, 0) + at(c, 0)) / 3, y = (at(a, 1) + at(b, 1) + at(c, 1)) / 3, z = (at(a, 2) + at(b, 2) + at(c, 2)) / 3;
      const double ny = (at(b, 2) - at(a, 2)) * (at(c, 0) - at(a, 0)) - (at(b, 0) - at(a, 0)) * (at(c, 2) - at(a, 2));
      const int style = st ? static_cast<int>(st->at(a * 4)) % 16 : -1;
      if (skin) {
        d.skin++;
        d.roof.at[placeOf(x, y, z)]++;
        d.roof.n++;
        continue;
      }
      d.stock++;
      if (style == BS_WALL_BRICK) d.brick++;
      if (style >= 8) {
        d.roof.at[placeOf(x, y, z)]++;
        d.roof.n++;
        if (ny > 1e-6) d.roofStock++;
      }
    }
  }
  return d;
}

/** is every triangle of the measured roof drawn, where it was measured – and no other roof? */
bool sameRoof(const Roof& measured, const Roof& now, std::string& why) {
  if (measured.n != now.n) {
    why = std::to_string(now.n) + " triangles of roof, measured " + std::to_string(measured.n);
    return false;
  }
  for (const auto& [place, n] : measured.at) {
    int have = 0;
    // (to a step of the mesh's whole numbers either way)
    for (long dx = -1; dx <= 1; dx++)
      for (long dy = -1; dy <= 1; dy++)
        for (long dz = -1; dz <= 1; dz++)
          if (const auto it = now.at.find({place[0] + dx, place[1] + dy, place[2] + dz}); it != now.at.end()) have += it->second;
    if (have < n) {
      why = "a triangle of the measured roof is not drawn";
      return false;
    }
  }
  return true;
}

void middle(const std::vector<double>& p, double& x, double& z) {
  x = z = 0;
  const size_t n = p.size() / 2;
  for (size_t i = 0; i < n; i++) {
    x += p[i * 2] / static_cast<double>(n);
    z += p[i * 2 + 1] / static_cast<double>(n);
  }
}

dom::El button(Game& game, const std::string& key, const std::string& value) {
  for (const dom::El& b : game.editorShell->inspector.querySelectorAll(".ed-btn"))
    if (b.dataset(key) == value) return b;
  return dom::El();
}

Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

struct Made {
  std::string tile, picture;
  int ring = -1;
  Drawn drawn;
};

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
  if (!plat::gl::createContext("game_editor_buildings26_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::native::savedFiles.clear();

  Made made;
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
    if (run == 0) made.tile = tileKey(gridIndex(carX, TILE), gridIndex(carZ, TILE));
    const size_t bar = made.tile.find('_');
    const double tx = gridStart(std::atoi(made.tile.substr(0, bar).c_str()), TILE) + TILE / 2, tz = gridStart(std::atoi(made.tile.substr(bar + 1).c_str()), TILE) + TILE / 2;

    if (run == 0) {
      game.enterEditor(tx, carY, tz);
      CHECK(game.state == "edit" && game.editor, "the editor is open");
      if (game.state != "edit") return 1;
      for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(made.tile) && game.app.tiles->settled()); i++) picture();
      for (int i = 0; i < 120; i++) picture();
      const auto found = game.app.tiles->tiles.find(made.tile);
      CHECK(found != game.app.tiles->tiles.end(), "the car's tile is loaded");
      if (found == game.app.tiles->tiles.end()) return 1;
      LoadedTile& tile = *found->second;
      ed::Editor& ed = *game.editor;
      const ed::PickWorld w = ed.world();
      // a house of the map of two storeys or more whose measured roof is not flat, standing alone
      double hx = 0, hz = 0;
      // (first one with a real ridge; else any roof that is not level; else any house of two storeys)
      for (int pass = 0; pass < 3 && made.ring < 0; pass++)
      for (size_t i = 0; i < ed::buildingCount(tile) && made.ring < 0; i++) {
        const std::vector<double> ring = ed::plainRing(ed::buildingRing(tile, i));
        if (ring.size() < 8) continue;
        const double area = std::abs(ringArea(ring));
        if (area < 60 || area > 400) continue;
        double cx = 0, cz = 0;
        middle(ring, cx, cz);
        if (std::abs(cx - tile.header.cx) > 200 || std::abs(cz - tile.header.cz) > 200) continue;
        bool alone = true;
        for (size_t k = 0; k < ed::buildingCount(tile) && alone; k++) {
          if (k == i) continue;
          const std::vector<double> other = ed::buildingRing(tile, k);
          for (size_t c = 0; c + 1 < other.size() && alone; c += 2) alone = std::hypot(other[c] - cx, other[c + 1] - cz) > 15;
        }
        if (!alone) continue;
        const ed::BuildingSpec m = ed::measureBuilding(tile, i);
        if (m.h < (pass == 0 ? 4.5 : 3.4) || m.r < (pass == 0 ? 1.5 : pass == 1 ? 0.4 : 0.0)) continue;
        // (really alone: nothing stands against any of its walls – the map has outlines within outlines)
        {
          const std::optional<ed::Thing> it = ed::pickThing(Vector3(cx, game.app.tiles->heightAt(cx, cz) + 200, cz), Vector3(0, -1, 0), w);
          if (!it || it->kind != "building" || it->ref.n != static_cast<int>(i)) continue;
          ed.select(it);
          bool free = true;
          for (size_t k = 0; k < ring.size() / 2 && free; k++) {
            const std::optional<ed::WallView> v = ed::wallView(ed, k);
            free = v && v->against.empty() && v->length > 3;
          }
          ed.select(std::nullopt);
          if (!free) continue;
        }
        made.ring = static_cast<int>(i);
        hx = cx;
        hz = cz;
      }
      CHECK(made.ring >= 0, "the tile has a house with a pitched roof standing alone (%zu outlines)", ed::buildingCount(tile));
      if (made.ring < 0) return 1;
      const double gy = game.app.tiles->heightAt(hx, hz);
      const std::optional<ed::Thing> met = ed::pickThing(Vector3(hx, gy + 200, hz), Vector3(0, -1, 0), w);
      CHECK(met && met->kind == "building" && met->ref.n == made.ring, "a tap on it: the house");
      if (!met || met->kind != "building") return 1;
      // its roof as it was measured: what the tile has of it
      const std::vector<ed::BakedHouse> houses = ed::bakedHouses(tile, {static_cast<size_t>(made.ring)});
      const Roof measured = measuredRoof(houses[0]);
      ed.select(met);
      const std::optional<ed::BuildingSpec> was = ed::buildingNow(ed);
      if (!was) return 1;
      std::printf("the house %d at %.1f, %.1f: %zu corners, %.2f m to the eaves, the ridge %.2f m above; its measured roof %zu triangles, the house %zu\n", made.ring, hx, hz, was->p.size() / 2, was->h, was->r, measured.n,
                  houses[0].idx.size() / 3);
      CHECK(was->keep && was->kept && measured.n >= 2, "the house is the map's own");
      // --- the inspector: "Add to this house" → Door, then a tap beside its first wall ---
      game.editorShell->open(hx, gy, hz);
      for (int i = 0; i < 30; i++) picture();
      ed.select(met);
      game.editorShell->refresh();
      const std::string words = game.editorShell->inspector.textContent();
      CHECK(words.find("Add to this house") != std::string::npos && words.find("Add to this house") < words.find("Turn"), "the inspector opens with \"Add to this house\"");
      dom::El door = button(game, "add", "door");
      CHECK(door, "the inspector offers a door");
      if (door) door.click();
      CHECK(game.editorShell->things->tool == "b26:door", "the door's tool is armed (%s)", game.editorShell->things->tool.c_str());
      {
        // (the middle of its longest wall that nothing stands against, 40 cm out of it, on the ground)
        size_t wall = 0;
        double longest = 0;
        const size_t n = was->p.size() / 2;
        for (size_t k = 0; k < n; k++) {
          const size_t j = (k + 1) % n;
          const double l = std::hypot(was->p[j * 2] - was->p[k * 2], was->p[j * 2 + 1] - was->p[k * 2 + 1]);
          const std::optional<ed::WallView> v = ed::wallView(ed, k);
          std::printf("wall %zu: %.2f m, %.2f m high, %zu stretches against a neighbour%s, %zu windows of the map\n", k, l, v ? v->height : 0.0, v ? v->against.size() : 0, v && v->party ? " (a party wall)" : "", v ? v->layout.w.windows.size() : 0);
          if (v && !v->against.empty()) continue;
          if (l > longest) {
            longest = l;
            wall = k;
          }
        }
        const size_t j = (wall + 1) % n;
        const double mx = (was->p[wall * 2] + was->p[j * 2]) / 2, mz = (was->p[wall * 2 + 1] + was->p[j * 2 + 1]) / 2;
        const double ox = -(was->p[j * 2 + 1] - was->p[wall * 2 + 1]) / longest, oz = (was->p[j * 2] - was->p[wall * 2]) / longest;
        const double px = mx + ox * 0.4, pz = mz + oz * 0.4;
        double cx = 0, cy = 0;
        const bool seen = game.editorShell->things->project(px, game.app.tiles->heightAt(px, pz), pz, cx, cy);
        CHECK(seen, "the wall's foot is in the picture");
        std::printf("the tap at %.0f, %.0f of the picture (wall %zu, %.2f m long)\n", cx, cy, wall, longest);
        ed::houseTap(*game.editorShell, "door", cx, cy);
        std::printf("the wall met: %ld; the hint: %s\n", game.editorShell->things->wall, game.editorShell->hint.textContent().c_str());
        game.editorShell->things->tool.clear();
      }
      std::optional<ed::BuildingSpec> s = ed::buildingNow(ed);
      size_t doors = 0, doorWall = 0;
      if (s)
        for (const auto& [wall, f] : s->fw)
          if (!f.doors.empty()) {
            doors += f.doors.size();
            doorWall = wall;
          }
      CHECK(s && s->keep && doors == 1, "a door on the house, the house kept (%zu doors)", doors);
      for (int i = 0; i < 5; i++) picture();
      {
        const Drawn d = drawn(tile, "");
        std::string why;
        CHECK(sameRoof(measured, d.roof, why), "the roof stays as measured: %s", why.c_str());
        CHECK(d.stock == houses[0].idx.size() / 3 && d.detail > 0, "the house's own %zu triangles drawn (%zu), the door's details (%zu)", houses[0].idx.size() / 3, d.stock, d.detail);
      }
      // --- two materials on the wall with the door: brick below, render above; the gable band another ---
      ed::WallMaterial brick, render;
      brick.st = BS_WALL_BRICK;
      brick.wc = "#b4583e";
      render.st = BS_WALL_HOUSE;
      render.wc = "#f0e8c8";
      game.editorShell->things->wall = static_cast<long>(doorWall);
      game.editorShell->refresh();
      dom::El ground = button(game, "part", "ground");
      CHECK(ground, "the wall view offers the ground floor");
      if (ground) ground.click();
      game.editorShell->refresh();
      dom::El brickBtn = button(game, "style", std::to_string(static_cast<int>(BS_WALL_BRICK)));
      CHECK(brickBtn, "… and facing brick");
      if (brickBtn) brickBtn.click();
      CHECK(ed::paintWall(ed, doorWall, "upper", render), "render above");
      ed::WallMaterial timber;
      timber.st = BS_WALL_PLAIN;
      timber.wc = "#806040";
      CHECK(ed::paintWall(ed, doorWall, "gable", timber), "the gable of its own");
      s = ed::buildingNow(ed);
      CHECK(s && s->keep && s->fw.count(doorWall) && s->fw.at(doorWall).band[ed::BAND_GROUND].st == BS_WALL_BRICK, "the wall's ground storey is brick, the house kept");
      for (int i = 0; i < 5; i++) picture();
      {
        const Drawn d = drawn(tile, "");
        std::string why;
        CHECK(d.brick >= 1 && d.stock > houses[0].idx.size() / 3, "the wall is cut: brick drawn (%zu triangles, %zu in all)", d.brick, d.stock);
        CHECK(sameRoof(measured, d.roof, why), "the roof still as measured: %s", why.c_str());
      }
      // --- a picture on the roof ---
      {
        ed::AssetsHost host;
        host.editor = &ed;
        host.t = [](const std::string& key, const TrParams& params) { return ed::text(key, "en", params); };
        host.openPanel = [](const std::string&) {};
        host.phone = [] { return true; };
        host.openLink = [](const std::string&) {};
        ed::AssetsUi assets(host);
        plat::native::wait(assets.readFile("roof_tiles_14_diff_1k.png", read("tests/fixtures/assets/brick.png")));
        if (assets.pending && assets.pending->meta.licence.spdx.empty()) {
          assets.pending->meta.licence.spdx = "CC0-1.0";
          assets.pending->meta.licence.own = true;
        }
        made.picture = assets.keepPending();
        CHECK(!made.picture.empty(), "a picture in the library");
      }
      CHECK(ed::setBuildingPicture(ed, true, made.picture), "the picture on the roof");
      s = ed::buildingNow(ed);
      CHECK(s && s->keep && s->rt == made.picture, "the house kept, its roof with the picture");
      for (int i = 0; i < 5; i++) picture();
      made.drawn = drawn(tile, made.picture);
      {
        std::string why;
        CHECK(made.drawn.skin >= 2 && made.drawn.roofStock == 0, "the roof drawn once, with the picture: %zu triangles of it, %zu of the stock roof facing up left", made.drawn.skin, made.drawn.roofStock);
        CHECK(sameRoof(measured, made.drawn.roof, why), "the roof's shape as measured, picture and edges together: %s", why.c_str());
      }
      // --- a picture of it for whoever reads the run (the artifact realmap-logs-*: out/buildings26-roof.png): the roof
      // with its picture seen from the side – ridge, eaves and corners without the stock look under them ---
      {
        ed::EditCamera& view = game.editorShell->view;
        view.top = false;
        view.x = hx;
        view.y = gy + was->h;
        view.z = hz;
        view.dist = 34;
        view.pitch = 0.95;
        view.yaw = 0.6;
        for (int i = 0; i < 20; i++) picture();
        const std::string file = std::string(std::filesystem::is_directory("out") ? "out/" : "") + "buildings26-roof.png";
        std::printf("%s: %s\n", file.c_str(), plat::gl::savePng(file, 800, 450) ? "written" : "NOT written");
      }
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
      // --- baked: the tile as a file has the house as it is drawn, the picture's triangles apart ---
      {
        Bytes file = read(mapDir + "tiles/" + made.tile + ".fsb");
        if (!file.empty() && plat::isGzip(file)) file = plat::gunzip(file);
        CHECK(!file.empty(), "the tile's file");
        std::string why;
        const std::optional<Bytes> baked = file.empty() ? std::nullopt : ed::bakedTile(tile, file, *game.app.patches, &why);
        CHECK(baked.has_value(), "the tile baked (%s)", why.c_str());
        if (baked) {
          UnpackedTile out = unpackTile(*baked);
          const bool skins = out.header.skins && std::find(out.header.skins->begin(), out.header.skins->end(), made.picture) != out.header.skins->end();
          const SectionArray* idx = out.get("skin_idx");
          CHECK(skins && idx && idx->size() == made.drawn.skin * 3, "the baked tile names the picture and has its %zu triangles (%zu)", made.drawn.skin, idx ? idx->size() / 3 : 0);
          UnpackedTile in = unpackTile(file);
          const SectionArray* before = in.get("bldg_idx");
          const SectionArray* after = out.get("bldg_idx");
          // (the bake writes the buildings as they are drawn – and leaves out what its own rules leave out: the count is
          // not the sum; what must hold: the roof's triangles with the picture are not among the buildings twice)
          CHECK(before && after && after->size() != before->size() && after->size() / 3 < before->size() / 3 + made.drawn.stock, "its buildings written anew (%zu → %zu triangles; the house's own %zu out, %zu drawn)",
                before ? before->size() / 3 : 0, after ? after->size() / 3 : 0, houses[0].idx.size() / 3, made.drawn.stock);
        }
      }
      CHECK(ed.finish("a door, brick below, a roof's picture", false).has_value(), "Done");
      game.leaveEditor("");
    }
    // --- in play, and in the game started again: the house as it was made ---
    for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(made.tile) && game.app.tiles->settled()); i++) picture();
    for (int i = 0; i < 60; i++) picture();
    CHECK(game.state == "drive", "driving (%s)", game.state.c_str());
    const auto there = game.app.tiles->tiles.find(made.tile);
    CHECK(there != game.app.tiles->tiles.end(), "the tile is there in play");
    if (there == game.app.tiles->tiles.end()) return 1;
    const Drawn d = drawn(*there->second, made.picture);
    CHECK(d.stock == made.drawn.stock && d.skin == made.drawn.skin && d.brick == made.drawn.brick && d.detail == made.drawn.detail && d.roofStock == 0, "run %d, in play: the same house (%zu stock, %zu picture, %zu brick, %zu details; were %zu, %zu, %zu, %zu)", run,
          d.stock, d.skin, d.brick, d.detail, made.drawn.stock, made.drawn.skin, made.drawn.brick, made.drawn.detail);
    CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0 && game.app.patches->count(patch::OpState::Applied) >= 1, "%s", game.app.patches->reportText().c_str());
    for (int i = 0; i < 5; i++) picture();
  }
  if (failures) {
    std::printf("game_editor_buildings26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_editor_buildings26_test: ok");
  return 0;
}
