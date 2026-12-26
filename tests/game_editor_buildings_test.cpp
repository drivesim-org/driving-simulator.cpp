// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Buildings made anew in the game on the real map (docs/EDITOR.md 4.8, slice B1): the editor opened at the
 * car's place, a house of the map selected by a tap, measured from its baked triangles; its inspector's
 * "turn" pressed, the house moved 12 m by the editor's move and given another storey – the baked house out
 * of the picture, the one made by the map's mesher in, its new outline in the collisions (somebody on foot
 * is stopped where it stands now and not where it stood); "Done".  Then the game started again: the patch
 * kept on the device makes the same house in the same place, nothing of it orphaned.
 *
 * The map is not part of the repository: without it (the original's public/map) the test is skipped.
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
#include "editor/tools/building.h"
#include "game/game.h"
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

size_t madeIndex(LoadedTile& t) {
  for (const auto& o : t.overlays)
    if (o.first == "bldg" && o.second->geometry && o.second->geometry->index) return o.second->geometry->index->count();
  return 0;
}

size_t bakedIndex(LoadedTile& t) {
  for (const ObjectPtr& o : t.group->children) {
    if (o->name != "bldg" || o->type != ObjectType::Mesh) continue;
    bool overlay = false;
    for (const auto& v : t.overlays) overlay = overlay || v.second.get() == o.get();
    if (overlay) continue;
    const Mesh& m = static_cast<Mesh&>(*o);
    return m.geometry && m.geometry->index ? m.geometry->index->count() : 0;
  }
  return 0;
}

void middle(const std::vector<double>& p, double& x, double& z) {
  x = z = 0;
  const size_t n = p.size() / 2;
  for (size_t i = 0; i < n; i++) {
    x += p[i * 2] / static_cast<double>(n);
    z += p[i * 2 + 1] / static_cast<double>(n);
  }
}

/** how many of the middles of an outline's walls stop somebody on foot (a building collides by its outline) */
size_t wallsInTheWay(Game& game, const std::vector<double>& p) {
  size_t n = 0;
  for (size_t i = 0; i + 1 < p.size(); i += 2) {
    const size_t j = (i + 2) % p.size();
    const double x = (p[i] + p[j]) / 2, z = (p[i + 1] + p[j + 1]) / 2;
    n += game.collider->circleBlocked(x, game.app.tiles->heightAt(x, z), z, 0.3) ? 1 : 0;
  }
  return n;
}

struct Made {
  std::string tile;
  int ring = -1;
  double oldX = 0, oldZ = 0, newX = 0, newZ = 0, h = 0;
  std::vector<double> oldP, newP;
  size_t made = 0, baked = 0;
  /** (B1) the new house's outline; the terraced house made anew in place */
  std::vector<double> houseP;
  int terraced = -1;
};

/** corners of the made walls that are blank (style + 16) */
size_t blankCorners(LoadedTile& t) {
  size_t n = 0;
  for (const auto& o : t.overlays) {
    if (o.first != "bldg" || !o.second->geometry) continue;
    const BufferAttribute& st = *o.second->geometry->getAttribute("astyle");
    for (size_t i = 0; i < st.length() / 4; i++) n += st.at(i * 4) >= 16 && st.at(i * 4) < 24 ? 1 : 0;
  }
  return n;
}

/** the map's wall triangles on an outline: how many face out of it, how many into it (by their winding) */
void wallFacing(LoadedTile& t, const std::vector<double>& ring, size_t& out, size_t& in) {
  out = in = 0;
  std::shared_ptr<Mesh> mesh;
  for (const ObjectPtr& o : t.group->children) {
    if (o->name != "bldg" || o->type != ObjectType::Mesh) continue;
    bool overlay = false;
    for (const auto& v : t.overlays) overlay = overlay || v.second.get() == o.get();
    if (!overlay) mesh = std::static_pointer_cast<Mesh>(o);
  }
  if (!mesh) return;
  const BufferAttribute& p = *mesh->geometry->position();
  AttrPtr idx = mesh->geometry->index;
  for (const auto& f : t.fullIndex)
    if (f.first == "bldg") idx = f.second;
  const TileHeader& h = t.header;
  const auto W = [&](size_t v, int k) { return k == 1 ? h.yBase + p.at(v * 3 + 1) * POS_Y_SCALE : (k == 0 ? h.cx : h.cz) + p.at(v * 3 + static_cast<size_t>(k)) * POS_XZ_SCALE; };
  for (size_t i = 0; i + 2 < idx->length(); i += 3) {
    const size_t a = static_cast<size_t>(idx->at(i)), b = static_cast<size_t>(idx->at(i + 1)), c = static_cast<size_t>(idx->at(i + 2));
    const double mx = (W(a, 0) + W(b, 0) + W(c, 0)) / 3, mz = (W(a, 2) + W(b, 2) + W(c, 2)) / 3;
    double best = 1e300;
    for (size_t k = 0; k + 1 < ring.size(); k += 2) {
      const size_t j = (k + 2) % ring.size();
      const double tt = projectOnSegment(mx, mz, ring[k], ring[k + 1], ring[j], ring[j + 1]);
      best = std::min(best, std::hypot(mx - (ring[k] + (ring[j] - ring[k]) * tt), mz - (ring[k + 1] + (ring[j + 1] - ring[k + 1]) * tt)));
    }
    if (best > 0.08) continue;
    const double ux = W(b, 0) - W(a, 0), uy = W(b, 1) - W(a, 1), uz = W(b, 2) - W(a, 2), vx = W(c, 0) - W(a, 0), vy = W(c, 1) - W(a, 1), vz = W(c, 2) - W(a, 2);
    const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx, l = std::hypot(nx, nz);
    if (l < 1e-9 || std::abs(ny) > 0.5 * std::hypot(nx, ny, nz)) continue;
    (pointInRing(mx + nx / l * 0.4, mz + nz / l * 0.4, ring) ? in : out)++;
  }
}

}  // namespace

int main() {
  // (what is said before a crash is not lost)
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_editor_buildings_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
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
    std::printf("run %d: driving\n", run);
    game.vehicle->getModelPosition(game.mpos.data());
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];
    if (run == 0) made.tile = tileKey(gridIndex(carX, TILE), gridIndex(carZ, TILE));
    const size_t bar = made.tile.find('_');
    const double tx = gridStart(std::atoi(made.tile.substr(0, bar).c_str()), TILE) + TILE / 2, tz = gridStart(std::atoi(made.tile.substr(bar + 1).c_str()), TILE) + TILE / 2;
    game.enterEditor(tx, carY, tz);
    CHECK(game.state == "edit" && game.editor, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(made.tile) && game.app.tiles->settled()); i++) picture();
    for (int i = 0; i < 120; i++) picture();
    const auto found = game.app.tiles->tiles.find(made.tile);
    CHECK(found != game.app.tiles->tiles.end(), "the car's tile is loaded");
    if (found == game.app.tiles->tiles.end()) return 1;
    LoadedTile& tile = *found->second;
    std::printf("run %d: the editor open, the tile %s there\n", run, made.tile.c_str());
    ed::Editor& ed = *game.editor;
    const ed::PickWorld w = ed.world();

    if (run == 0) {
      // a house of some size, not in the middle of others: nothing within 25 m of where it goes
      for (size_t i = 0; i < ed::buildingCount(tile) && made.ring < 0; i++) {
        const std::vector<double> ring = ed::plainRing(ed::buildingRing(tile, i));
        if (ring.size() != 8) continue;
        const double area = std::abs(ringArea(ring));
        if (area < 80 || area > 300) continue;
        double cx = 0, cz = 0;
        middle(ring, cx, cz);
        if (std::abs(cx - tile.header.cx) > 200 || std::abs(cz - tile.header.cz) > 200) continue;
        bool alone = true;
        for (size_t k = 0; k < ed::buildingCount(tile) && alone; k++) {
          if (k == i) continue;
          const std::vector<double> other = ed::buildingRing(tile, k);
          for (size_t c = 0; c + 1 < other.size() && alone; c += 2) alone = std::hypot(other[c] - cx, other[c + 1] - (cz - 12)) > 25 && std::hypot(other[c] - cx, other[c + 1] - cz) > 18;
        }
        if (!alone) continue;
        made.ring = static_cast<int>(i);
        made.oldX = cx;
        made.oldZ = cz;
      }
      CHECK(made.ring >= 0, "the tile has a house standing alone (%zu outlines)", ed::buildingCount(tile));
      if (made.ring < 0) return 1;
      std::printf("the house %d at %.1f, %.1f\n", made.ring, made.oldX, made.oldZ);
      const double gy = game.app.tiles->heightAt(made.oldX, made.oldZ);
      const std::optional<ed::Thing> met = ed::pickThing(Vector3(made.oldX, gy + 200, made.oldZ), Vector3(0, -1, 0), w);
      CHECK(met && met->kind == "building" && met->ref.n == made.ring, "a tap on it: the house (%s)", met ? met->kind.c_str() : "nothing");
      if (!met || met->kind != "building") return 1;
      ed.select(met);
      const std::optional<ed::BuildingSpec> was = ed::buildingNow(ed);
      CHECK(was && was->p.size() == 8 && was->h > 2 && was->h < 30 && was->r >= 0 && was->r < 12, "measured: %zu corners, %.2f m to the eaves, the ridge %.2f m above, roof %s, walls %s (style %d), roof %s (style %d)", was ? was->p.size() / 2 : 0,
            was ? was->h : 0, was ? was->r : 0, was ? was->roof.c_str() : "", was ? was->wc.c_str() : "", was ? was->st : -1, was ? was->rc.c_str() : "", was ? was->rs : -1);
      const size_t whole = bakedIndex(tile);
      made.oldP = was->p;
      const size_t blockedBefore = wallsInTheWay(game, made.oldP);
      // its inspector: "turn" pressed (+15°)
      game.editorShell->refresh();
      dom::El more;
      for (const dom::El& row : game.editorShell->inspector.querySelectorAll(".ed-building .ed-line"))
        if (row.dataset("act") == "turn") {
          const std::vector<dom::El> steps = row.querySelectorAll(".ed-step");
          if (!steps.empty()) more = steps.back();
        }
      CHECK(more, "the building's inspector has a turn button");
      if (more) more.click();
      std::printf("turned\n");
      CHECK(ed.session.cursor == 1 && madeIndex(tile) > 0 && bakedIndex(tile) < whole, "turned: made anew (%zu), the baked house out (%zu of %zu)", madeIndex(tile), bakedIndex(tile), whole);
      // moved 12 m north and a storey higher
      CHECK(ed.selected && ed.moveTo(ed.selected->x, ed.selected->z - 12) && ed.session.cursor == 2, "moved 12 m");
      if (!was || !ed.selected) return 1;
      Json m = Json::makeObject();
      made.h = ed::storeysHeight(ed::storeysOf(was->h) + 1);
      m.set("h", Json(made.h));
      CHECK(ed::changeBuilding(ed, m, "ed.step.height") && ed.session.cursor == 3, "a storey more");
      const std::optional<ed::BuildingSpec> now = ed::buildingNow(ed);
      CHECK(now.has_value(), "the house is still selected");
      if (!now) return 1;
      middle(now->p, made.newX, made.newZ);
      made.newP = now->p;
      {
        // the map's walls face out of their houses (the mask of a shared wall goes by it)
        size_t out = 0, in = 0;
        wallFacing(tile, ed::buildingRing(tile, static_cast<size_t>(made.ring)), out, in);
        CHECK(out >= 4 && out >= 9 * in, "the house's walls face out of it (%zu out, %zu in)", out, in);
      }
      // --- (B1) a terraced house: made anew where it stands, its wall against the neighbour blank ---
      for (size_t i = 0; i < ed::buildingCount(tile) && made.terraced < 0; i++) {
        if (static_cast<int>(i) == made.ring) continue;
        const std::vector<double> ring = ed::plainRing(ed::buildingRing(tile, i));
        if (ring.size() < 8 || std::abs(ringArea(ring)) < 60) continue;
        double cx = 0, cz = 0;
        middle(ring, cx, cz);
        if (std::abs(cx - tile.header.cx) > 200 || std::abs(cz - tile.header.cz) > 200 || std::hypot(cx - made.newX, cz - made.newZ) < 40) continue;
        std::vector<std::vector<double>> others;
        for (size_t k = 0; k < ed::buildingCount(tile); k++)
          if (k != i) {
            std::vector<double> o = ed::buildingRing(tile, k);
            double ox = 0, oz = 0;
            middle(o, ox, oz);
            if (std::hypot(ox - cx, oz - cz) < 60) others.push_back(std::move(o));
          }
        const std::vector<bool> party = ed::partyWalls(ring, others);
        if (std::count(party.begin(), party.end(), true) != 1) continue;
        const double gy2 = game.app.tiles->heightAt(cx, cz);
        const std::optional<ed::Thing> hit = ed::pickThing(Vector3(cx, gy2 + 200, cz), Vector3(0, -1, 0), w);
        if (!hit || hit->kind != "building" || hit->ref.n != static_cast<int>(i)) continue;
        ed.select(hit);
        made.terraced = static_cast<int>(i);
        size_t out = 0, in = 0;
        wallFacing(tile, ed::buildingRing(tile, i), out, in);
        std::printf("the terraced house %zu at %.1f, %.1f: %zu walls out, %zu in (the neighbour's)\n", i, cx, cz, out, in);
      }
      CHECK(made.terraced >= 0, "the tile has a terraced house");
      if (made.terraced >= 0) {
        const size_t blankBefore = blankCorners(tile);
        Json m = Json::makeObject();
        m.set("wc", Json("#b07050"));
        // (2.6.0: a house of the map recoloured stays the map's own – its walls and roof as measured, none blanked)
        const bool done = ed::changeBuilding(ed, m, "ed.step.look");
        const std::optional<ed::BuildingSpec> kept = ed::buildingNow(ed);
        CHECK(done && kept && kept->keep && blankCorners(tile) == blankBefore, "recoloured: still the map's own house (%zu blank corners, %zu before)", blankCorners(tile), blankBefore);
      }
      // --- (B1) a new house where none stands: a rectangle of three taps ---
      {
        double hx = 0, hz = 0;
        bool found = false;
        for (double dz = -150; dz <= 150 && !found; dz += 10)
          for (double dx = -150; dx <= 150 && !found; dx += 10) {
            const double x = tile.header.cx + dx, z = tile.header.cz + dz;
            bool clear = std::hypot(x - made.newX, z - made.newZ) > 40 && std::hypot(x - made.oldX, z - made.oldZ) > 40;
            for (size_t k = 0; k < ed::buildingCount(tile) && clear; k++) {
              const std::vector<double> o = ed::buildingRing(tile, k);
              for (size_t c = 0; c + 1 < o.size() && clear; c += 2) clear = std::hypot(o[c] - x, o[c + 1] - z) > 30;
            }
            if (clear && game.app.tiles->heightAt(x, z) == game.app.tiles->heightAt(x, z)) {
              hx = x;
              hz = z;
              found = true;
            }
          }
        CHECK(found, "a free place for a new house");
        if (found) {
          CHECK(ed::addBuilding(ed, {hx - 5, hz - 4, hx + 5, hz - 4, hx + 5, hz + 4}, 2, "gable"), "a new house at %.1f, %.1f", hx, hz);
          CHECK(ed.selected && ed.selected->kind == "building" && !ed.selected->ref.p.empty(), "it is selected");
          const std::optional<ed::BuildingSpec> house = ed::buildingNow(ed);
          if (house) made.houseP = house->p;
          for (int i = 0; i < 10; i++) picture();
          CHECK(made.houseP.size() == 8 && wallsInTheWay(game, made.houseP) == 4, "somebody on foot is stopped by its walls (%zu of 4)", made.houseP.size() == 8 ? wallsInTheWay(game, made.houseP) : 0);
          const double hy = game.app.tiles->heightAt(hx, hz);
          const std::optional<ed::Thing> on = ed::pickThing(Vector3(hx + 1, hy + 200, hz + 1), Vector3(0, -1, 0), w);
          CHECK(on && on->kind == "building" && on->ref.p == ed.selected->ref.p, "a tap on it finds it");
        }
      }
      CHECK(std::abs(made.newZ - (made.oldZ - 12)) < 0.1 && std::abs(made.newX - made.oldX) < 0.1, "its middle 12 m north (%.2f, %.2f)", made.newX - made.oldX, made.newZ - made.oldZ);
      for (int i = 0; i < 20; i++) picture();
      made.made = madeIndex(tile);
      made.baked = bakedIndex(tile);
      const double ny = game.app.tiles->heightAt(made.newX, made.newZ);
      CHECK(wallsInTheWay(game, made.newP) == 4, "somebody on foot is stopped by its new walls (%zu of 4)", wallsInTheWay(game, made.newP));
      CHECK(blockedBefore >= 3 && wallsInTheWay(game, made.oldP) == 0, "and not where they stood (%zu of 4 before, %zu now)", blockedBefore, wallsInTheWay(game, made.oldP));
      const std::optional<ed::Thing> again = ed::pickThing(Vector3(made.newX, ny + 200, made.newZ), Vector3(0, -1, 0), w);
      CHECK(again && again->kind == "building" && again->ref.n == made.ring, "a tap on the new house finds it");
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
      // --- (B1) the tile goes (far away) and comes again: the houses made anew and the new one with it, no old one back ---
      {
        const double cx0 = tile.header.cx, cz0 = tile.header.cz;
        game.app.tiles->update(cx0 + 20000, cz0 + 20000);
        CHECK(!game.app.tiles->tiles.count(made.tile), "the tile is let go far away");
        for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(made.tile) && game.app.tiles->settled()); i++) picture();
        for (int i = 0; i < 30; i++) picture();
        const auto back = game.app.tiles->tiles.find(made.tile);
        CHECK(back != game.app.tiles->tiles.end(), "and comes again");
        if (back != game.app.tiles->tiles.end())
          CHECK(madeIndex(*back->second) == made.made && bakedIndex(*back->second) == made.baked, "the same houses again, no old one back (%zu / %zu indices, were %zu / %zu)", madeIndex(*back->second), bakedIndex(*back->second), made.made, made.baked);
      }
      CHECK(ed.finish("a house moved", false).has_value(), "Done");
      std::printf("the house %d of %s: made anew of %zu indices, the tile's own %zu (of %zu)\n", made.ring, made.tile.c_str(), made.made, made.baked, whole);
    } else {
      // --- the game started again: the house made anew from the patch on the device ---
      for (int i = 0; i < 20; i++) picture();
      CHECK(madeIndex(tile) == made.made && bakedIndex(tile) == made.baked, "the same house again: %zu / %zu indices (%zu / %zu)", madeIndex(tile), bakedIndex(tile), made.made, made.baked);
      CHECK(wallsInTheWay(game, made.newP) == 4 && wallsInTheWay(game, made.oldP) == 0, "in the collisions where it stands now, not where it stood (%zu, %zu)", wallsInTheWay(game, made.newP), wallsInTheWay(game, made.oldP));
      CHECK(made.houseP.size() == 8 && wallsInTheWay(game, made.houseP) == 4, "the new house stands (%zu of 4)", made.houseP.size() == 8 ? wallsInTheWay(game, made.houseP) : 0);
      {
        // (2.6.0: the terraced house recoloured is still the map's own, in play too)
        bool kept = made.terraced < 0;
        for (const ed::Remade& m : ed::remadeBuildings(*game.app.patches, tile)) kept = kept || (!m.fresh() && m.ring == static_cast<size_t>(made.terraced) && m.spec.keep);
        CHECK(kept, "the terraced house is kept as the map has it");
      }
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0 && game.app.patches->count(patch::OpState::Applied) >= 1, "%s", game.app.patches->reportText().c_str());
    }
    game.leaveEditor("");
    for (int i = 0; i < 5; i++) picture();
  }
  if (failures) {
    std::printf("game_editor_buildings_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_editor_buildings_test: ok");
  return 0;
}
