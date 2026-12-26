// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Parking as it is DRAWN, in the game on the real map (2.6.0, lane s – the user's request 1: "I made a parking
 * area, selected that there should be parked cars, but they did not appear.  Also no parking lines are drawn"):
 *
 *  - More → Parking → "New parking area": a small field tapped askew on open ground near the car (22 × 11 m, turned,
 *    its far side askew – as a finger taps it), "Cars parked: All" – a car stands in every bay IN THE PICTURE (the
 *    instances of the meshes "parkedCars" of the tiles' groups, each on the ground under it), its lines are in the
 *    picture (the overlay "pmark", a hand's breadth above the ground), and the PIXELS say so: seen from above, the
 *    picture with lines is brighter in thousands of places than without, with cars other than without;
 *  - a second field on the steepest open ground near by, a third of 11 × 6 m: the same;
 *  - a field too small for a bay: the inspector says so;
 *  - a street's section strip gets a band "Parking": cars are drawn in its bays;
 *  - Done, and the game started again: all of it is drawn again.
 *
 * Pictures (PNG) of the fields go to the folder out/ when there is one (CI's real-map job keeps it as an artifact).
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"
#include "editor/tools/parking.h"
#include "editor/tools/section.h"
#include "game/game.h"
#include "patch/parking.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
#include "world/cover.h"
#include "spatial/grid.h"
#include "world/xsection.h"
#include "worldgen/parking.h"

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

constexpr int W = 800, H = 450;

void forgetDevice() {
  plat::localStorage().removeItem(ed::SESSION_KEY);
  patch::PatchStore store;
  while (!store.list.empty()) store.remove(store.list[0].id);
}

void carsUnder(const ObjectPtr& o, std::vector<std::array<double, 3>>& out) {
  if (!o || !o->visible) return;
  if (const auto mesh = std::dynamic_pointer_cast<InstancedMesh>(o); mesh && mesh->name == "parkedCars") {
    Matrix4 m;
    for (int i = 0; i < mesh->count; i++) {
      mesh->getMatrixAt(i, m);
      out.push_back({m.elements[12], m.elements[13], m.elements[14]});
    }
  }
  for (const ObjectPtr& c : o->children) carsUnder(c, out);
}

/** where the cars of the PICTURE stand: every instance of a shown mesh "parkedCars" of the loaded tiles */
std::vector<std::array<double, 3>> drawnCars(TileManager& tiles) {
  std::vector<std::array<double, 3>> out;
  for (auto& e : tiles.tiles) carsUnder(e.second->group, out);
  return out;
}

/** the corners of the parking paint in the PICTURE (three per triangle, world metres) */
std::vector<std::array<double, 3>> drawnPaint(TileManager& tiles) {
  std::vector<std::array<double, 3>> out;
  for (auto& e : tiles.tiles) {
    LoadedTile& t = *e.second;
    if (!t.group || !t.group->visible) continue;
    for (const auto& o : t.overlays) {
      if (o.first != "pmark" || !o.second || !o.second->visible || !o.second->geometry || !o.second->geometry->index) continue;
      if (std::find(t.group->children.begin(), t.group->children.end(), ObjectPtr(o.second)) == t.group->children.end()) continue;
      const BufferGeometry& g = *o.second->geometry;
      const BufferAttribute& p = *g.position();
      for (size_t i = 0; i < g.index->length(); i++) {
        const size_t k = static_cast<size_t>(g.index->at(i));
        out.push_back({o.second->position.x + p.at(k * 3) * o.second->scale.x, o.second->position.y + p.at(k * 3 + 1) * o.second->scale.y, o.second->position.z + p.at(k * 3 + 2) * o.second->scale.z});
      }
    }
  }
  return out;
}

struct Box {
  double x0 = 1e18, z0 = 1e18, x1 = -1e18, z1 = -1e18;
  explicit Box(const std::vector<double>& ring) {
    for (size_t i = 0; i + 1 < ring.size(); i += 2) {
      x0 = std::min(x0, ring[i]);
      x1 = std::max(x1, ring[i]);
      z0 = std::min(z0, ring[i + 1]);
      z1 = std::max(z1, ring[i + 1]);
    }
  }
  bool has(double x, double z, double by = 0.6) const { return x >= x0 - by && x <= x1 + by && z >= z0 - by && z <= z1 + by; }
};

/** a field of `along` × `deep` metres turned by `turn` degrees round (cx, cz), its far side askew by `skew` metres – corners to the centimetre, as tapped */
std::vector<double> tappedField(double cx, double cz, double along, double deep, double turn, double skew) {
  const double a = turn * 3.141592653589793 / 180, c = std::cos(a), s = std::sin(a);
  const std::vector<std::array<double, 2>> p = {{-along / 2, -deep / 2}, {along / 2, -deep / 2}, {along / 2 + skew * 0.4, deep / 2 + skew}, {-along / 2 + skew * 0.3, deep / 2 - skew * 0.2}};
  std::vector<double> out;
  for (const auto& q : p) out.insert(out.end(), {std::round((cx + q[0] * c - q[1] * s) * 100) / 100, std::round((cz + q[0] * s + q[1] * c) * 100) / 100});
  return out;
}

/** what was found of a field in the picture */
struct Seen {
  size_t cars = 0;
  double carOff = 0;
  size_t paintTris = 0;
  double paintLow = 0, paintHigh = 0;
};
Seen look(TileManager& tiles, const std::vector<double>& field) {
  Seen s;
  const Box box(field);
  for (const auto& c : drawnCars(tiles)) {
    if (!pointInRing(c[0], c[2], field)) continue;
    s.cars++;
    s.carOff = std::max(s.carOff, std::abs(c[1] - tiles.heightAt(c[0], c[2])));
  }
  const std::vector<std::array<double, 3>> paint = drawnPaint(tiles);
  s.paintLow = 1e9;
  s.paintHigh = -1e9;
  for (size_t i = 0; i + 2 < paint.size(); i += 3) {
    if (!box.has(paint[i][0], paint[i][2])) continue;
    s.paintTris++;
    for (size_t k = i; k < i + 3; k++) {
      const double above = paint[k][1] - tiles.heightAt(paint[k][0], paint[k][2]);
      s.paintLow = std::min(s.paintLow, above);
      s.paintHigh = std::max(s.paintHigh, above);
    }
  }
  return s;
}

}  // namespace

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(W, H, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_parking_drawn_test", W, H)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
  plat::native::savedFiles.clear();
  const bool pictures = std::filesystem::is_directory("out");

  std::vector<double> askew, steep, small;
  size_t askewBays = 0, steepBays = 0, smallBays = 0, stripCars = 0;
  int stripEdge = -1;
  {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, W, H});
    dom::native::setRect(ui, {0, 0, W, H});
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
    game.settings.editorSave = "device";
    game.vehicle->getModelPosition(game.mpos.data());
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];
    TileManager& tiles = *game.app.tiles;
    World& world = *game.app.world;

    game.enterEditor(carX, carY, carZ);
    CHECK(game.state == "edit", "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 30; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    const ed::ShellHost& host = shell.hostOf();
    const auto more = [&](const std::string& key) {
      shell.moreBtn.click();
      dom::El entry;
      for (const dom::El& e : shell.panel.querySelectorAll(".ed-more-entry"))
        if (e.dataset("more") == key) entry = e;
      CHECK(entry, "More offers %s", key.c_str());
      if (entry) entry.click();
      return static_cast<bool>(entry);
    };
    /** the picture's pixels with the view straight down on a place, from `dist` metres */
    const auto pixels = [&](double x, double z, double dist) {
      shell.view.setTop(true);
      shell.view.x = x;
      shell.view.z = z;
      shell.view.y = tiles.heightAt(x, z);
      shell.view.dist = dist;
      shell.view.yaw = 0;
      for (int i = 0; i < 4; i++) picture();
      std::vector<uint8_t> px(static_cast<size_t>(game.app.renderer.bufferWidth()) * static_cast<size_t>(game.app.renderer.bufferHeight()) * 4);
      game.app.renderer.readPixels(0, 0, game.app.renderer.bufferWidth(), game.app.renderer.bufferHeight(), px.data());
      return px;
    };
    const auto shot = [&](const std::string& name) {
      if (pictures) std::printf("picture out/%s.png: %s\n", name.c_str(), plat::gl::savePng("out/" + name + ".png", game.app.renderer.bufferWidth(), game.app.renderer.bufferHeight()) ? "written" : "NOT written");
    };

    // --- open ground near the car: places where a field of 26 × 16 m meets nothing but the ground ---
    struct Spot {
      double x, z, drop;
    };
    std::vector<Spot> spots;
    {
      SurfaceHit hit;
      const Vector3 down(0, -1, 0);
      for (int ring = 1; ring <= 7 && spots.size() < 24; ring++) {
        for (int k = 0; k < ring * 8 && spots.size() < 24; k++) {
          const double a = k * 2 * 3.141592653589793 / (ring * 8), x = carX + std::cos(a) * ring * 28, z = carZ + std::sin(a) * ring * 28;
          bool open = true;
          double lo = 1e9, hi = -1e9;
          for (int i = -2; i <= 2 && open; i++)
            for (int j = -1; j <= 1 && open; j++) {
              const double px = x + i * 6.5, pz = z + j * 8, y = tiles.heightAt(px, pz);
              if (!(y == y) || world.surfaceAt(px, pz, y + 2, hit)) open = false;
              else if (const std::optional<ed::Thing> t = ed::pickThing(Vector3(px, y + 80, pz), down, ed.world()); !t || t->kind != "ground" || std::abs(t->y - y) > 0.5) open = false;
              lo = std::min(lo, y);
              hi = std::max(hi, y);
            }
          if (open) spots.push_back({x, z, hi - lo});
        }
      }
    }
    std::printf("%zu places of open ground near the car\n", spots.size());
    CHECK(spots.size() >= 3, "open ground near the car for three fields: %zu", spots.size());
    if (spots.size() < 3) return 1;
    // the nearest for the field tapped askew, the steepest for the one on the slope, another for the small one
    const Spot first = spots[0];
    size_t steepest = 1;
    for (size_t i = 1; i < spots.size(); i++)
      if (spots[i].drop > spots[steepest].drop) steepest = i;
    const Spot slope = spots[steepest];
    const Spot third = spots[steepest == 1 ? 2 : 1];

    /** More → Parking → New parking area, the corners tapped, finished, "Cars parked: All" */
    const auto make = [&](const std::vector<double>& field, const char* what) -> size_t {
      if (!more("ed.park.title")) return 0;
      shell.panel.querySelector(".ed-park-new").click();
      CHECK(!shell.tool.hidden(), "%s: drawing its outline", what);
      for (size_t i = 0; i + 1 < field.size(); i += 2) host.placeTap(field[i], tiles.heightAt(field[i], field[i + 1]), field[i + 1]);
      shell.tool.querySelector(".ed-tool-finish").click();
      CHECK(ed.selected && ed.selected->kind == "area" && patch::isParking(ed.selected->record.at("rule")), "%s: the parking area is selected", what);
      if (!ed.selected) return 0;
      picture();
      const std::vector<dom::El> shares = shell.inspector.querySelectorAll(".ed-park-cars .ed-choice");
      CHECK(shares.size() == 5, "%s: the inspector offers how many cars are parked (%zu choices)", what, shares.size());
      if (shares.size() == 5) shares[4].click();
      picture();
      CHECK(ed.selected && ed.selected->record.at("rule").at("parking").at("q").asNum() == 1, "%s: \"All\" chosen", what);
      return patch::parkingBays(field, ed.selected ? ed.selected->record.at("rule").at("parking") : Json()).size();
    };
    const auto drawn = [&](const std::vector<double>& field, size_t bays, size_t least, const char* what) {
      const Seen s = look(tiles, field);
      std::printf("%s: %zu bays, %zu cars drawn (%.3f m off the ground at most), %zu triangles of paint (%.3f … %.3f m above the ground)\n", what, bays, s.cars, s.carOff, s.paintTris,
                  s.paintLow, s.paintHigh);
      CHECK(bays >= least, "%s: bays in the field: %zu", what, bays);
      CHECK(s.cars == bays, "%s: a car DRAWN in every bay: %zu of %zu", what, s.cars, bays);
      CHECK(s.carOff < 0.06, "%s: each on the ground under it (%.3f m off)", what, s.carOff);
      CHECK(s.paintTris >= bays * 16, "%s: its lines DRAWN: %zu triangles", what, s.paintTris);
      CHECK(s.paintTris == 0 || (s.paintLow > 0.01 && s.paintHigh < 0.09), "%s: the paint lies on the ground: %.3f … %.3f m above it", what, s.paintLow, s.paintHigh);
    };

    // --- the user's case: a small field tapped askew, cars chosen ---
    askew = tappedField(first.x, first.z, 22, 11, 17, 1.5);
    {
      const Seen before = look(tiles, askew);
      CHECK(before.cars == 0 && before.paintTris == 0, "nothing parked, nothing painted there before");
      askewBays = make(askew, "the field tapped askew");
      drawn(askew, askewBays, 7, "the field tapped askew");
      CHECK(tiles.coverAt(first.x, first.z) == COVER_ASPHALT, "the ground under it is asphalt: %d", tiles.coverAt(first.x, first.z));
      // … and the pixels: seen from above, with and without the lines, with and without the cars
      const std::vector<uint8_t> all = pixels(first.x, first.z, 46);
      shot("parking-askew");
      ed.setParking("q", Json(0));
      const std::vector<uint8_t> noCars = pixels(first.x, first.z, 46);
      ed.setParking("lines", Json(false));
      const std::vector<uint8_t> bare = pixels(first.x, first.z, 46);
      size_t brighter = 0, other = 0;
      for (size_t i = 0; i + 3 < bare.size(); i += 4) {
        const int a = noCars[i] + noCars[i + 1] + noCars[i + 2], b = bare[i] + bare[i + 1] + bare[i + 2];
        if (a - b > 60) brighter++;
        if (std::abs(all[i] - noCars[i]) + std::abs(all[i + 1] - noCars[i + 1]) + std::abs(all[i + 2] - noCars[i + 2]) > 90) other++;
      }
      std::printf("seen from above: %zu pixels brighter with the lines, %zu pixels other with the cars (of %zu)\n", brighter, other, bare.size() / 4);
      CHECK(brighter > 600, "the lines are SEEN: %zu pixels brighter with them", brighter);
      CHECK(other > bare.size() / 4 / 100, "the cars are SEEN: %zu pixels other with them", other);
      CHECK(ed.undo() && ed.undo(), "lines and cars back");
      picture();
      drawn(askew, askewBays, 7, "the field tapped askew, again");
    }

    // --- on the slope ---
    steep = tappedField(slope.x, slope.z, 22, 11, 61, -1.2);
    std::printf("the steepest open ground: %.2f m of height over the field\n", slope.drop);
    steepBays = make(steep, "the field on the slope");
    drawn(steep, steepBays, 6, "the field on the slope");
    pixels(slope.x, slope.z, 46);
    shot("parking-slope");

    // --- a small one ---
    small = tappedField(third.x, third.z, 11, 6, 33, 0.4);
    smallBays = make(small, "the small field");
    drawn(small, smallBays, 3, "the small field");
    pixels(third.x, third.z, 30);
    shot("parking-small");

    // --- too small for a bay: it says so ---
    {
      const Spot& at = spots.size() > 3 ? spots[3] : third;
      const std::vector<double> tiny = tappedField(at.x + (spots.size() > 3 ? 0 : 14), at.z, 6, 3.2, 21, 0.1);
      if (more("ed.park.title")) {
        shell.panel.querySelector(".ed-park-new").click();
        for (size_t i = 0; i + 1 < tiny.size(); i += 2) host.placeTap(tiny[i], carY, tiny[i + 1]);
        shell.tool.querySelector(".ed-tool-finish").click();
        picture();
        const dom::El note = shell.inspector.querySelector(".ed-park-small");
        CHECK(note && !note.textContent().empty(), "a field of 6 × 3.2 m: the inspector says that no bay fits");
        CHECK(shell.inspector.querySelector(".ed-park-make-one"), "… and offers a single bay");
        CHECK(ed.undo(), "taken away again");
      }
    }

    // --- a street's parking strip: cars in its bays ---
    {
      std::vector<const Edge*> roads;
      world.edgesInBox(carX - 250, carZ - 250, carX + 250, carZ + 250, [&](const Edge& e) {
        if ((e.flags & (EF_BRIDGE | EF_TUNNEL)) || e.len < 70 || e.len > 400 || e.lanesF + e.lanesB < 1 || e.no != 0 || e.width < 4) return;
        if ((e.xl && e.xl->p && *e.xl->p != PARK_NONE) || (e.xr && e.xr->p && *e.xr->p != PARK_NONE)) return;
        roads.push_back(&e);
      });
      std::printf("%zu streets without parking near the car\n", roads.size());
      size_t bays = 0, before = 0;
      const auto inStrip = [&](const Edge& e, const gen::SideParking& sp) {
        size_t n = 0;
        PolyProjection pr;
        for (const auto& c : drawnCars(tiles)) {
          projectOnPolyline(e.pl, c[0], c[2], pr);
          if (pr.s > 0.2 && pr.s < e.len - 0.2 && -pr.off > sp.inner - 0.1 && -pr.off < sp.outer + 0.1) n++;
        }
        return n;
      };
      for (size_t i = 0; i < roads.size() && i < 12 && stripEdge < 0; i++) {
        const int id = roads[i]->id;
        PolySample s;
        samplePolyline(roads[i]->pl, roads[i]->len / 2, s);
        ed.select(ed::edgeThing(*roads[i], s.x, s.y, s.z));
        const bool done = ed.changeRoads([](const ed::Thing& road) {
          ed::Section sec = ed::sectionOf(road.record);
          if (!ed::addBand(sec, "park", 1)) return Json::makeObject();
          return ed::sectionChange(road.record, sec);
        });
        if (!done) continue;
        for (int k = 0; k < 3000 && ed.netBusy > 0; k++) picture();
        plat::native::wait(ed.settled());
        for (int k = 0; k < 10; k++) picture();
        const Edge* e = world.edges[id];
        const std::optional<gen::SideParking> sp = e ? gen::sideParking(*e, -1) : std::nullopt;
        if (!e || !sp || sp->bays.size() < 8) {
          std::printf("road %d: %zu bays – another one\n", id, sp ? sp->bays.size() : 0);
          ed.undo();
          for (int k = 0; k < 3000 && ed.netBusy > 0; k++) picture();
          plat::native::wait(ed.settled());
          continue;
        }
        stripEdge = id;
        bays = sp->bays.size();
        stripCars = inStrip(*e, *sp);
        std::printf("road %d (%s, %.0f m): a strip of %zu bays on its right, %zu cars drawn in it\n", id, e->name.c_str(), e->len, bays, stripCars);
        samplePolyline(e->pl, e->len / 2, s);
        pixels(s.x, s.z, 60);
        shot("parking-strip");
        // (taken away again: its cars go; put back: they stand again)
        ed.undo();
        for (int k = 0; k < 3000 && ed.netBusy > 0; k++) picture();
        plat::native::wait(ed.settled());
        for (int k = 0; k < 10; k++) picture();
        before = world.edges[id] ? inStrip(*world.edges[id], *sp) : 0;
        ed.redo();
        for (int k = 0; k < 3000 && ed.netBusy > 0; k++) picture();
        plat::native::wait(ed.settled());
        for (int k = 0; k < 10; k++) picture();
        CHECK(world.edges[id] && inStrip(*world.edges[id], *sp) == stripCars, "the strip put back: the same cars drawn");
      }
      CHECK(stripEdge >= 0, "a street near the car got a band \"Parking\"");
      CHECK(stripCars >= bays / 4 && stripCars >= 2, "cars are DRAWN in the strip's bays: %zu of %zu bays", stripCars, bays);
      CHECK(before < stripCars, "without the strip fewer stand there: %zu", before);
    }

    // Done
    shell.doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive");
    for (int i = 0; i < 120; i++) picture();
    // (in the drive, too: the same picture)
    CHECK(look(tiles, askew).cars == askewBays && look(tiles, askew).paintTris >= askewBays * 16, "after Done: the field's cars and lines are drawn");
  }

  // the game started again
  if (!failures) {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, W, H});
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
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    for (int i = 0; i < 300; i++) picture();
    TileManager& tiles = *game.app.tiles;
    for (const auto& [field, bays, what] : {std::tuple<std::vector<double>, size_t, const char*>{askew, askewBays, "askew"}, {steep, steepBays, "on the slope"}, {small, smallBays, "small"}}) {
      const Seen s = look(tiles, field);
      CHECK(s.cars == bays && s.carOff < 0.06, "started again, the field %s: %zu cars drawn of %zu bays, %.3f m off the ground", what, s.cars, bays, s.carOff);
      CHECK(s.paintTris >= bays * 16 && s.paintLow > 0.01 && s.paintHigh < 0.09, "started again, the field %s: its lines drawn (%zu triangles, %.3f … %.3f m)", what, s.paintTris, s.paintLow, s.paintHigh);
    }
    if (stripEdge >= 0) {
      const Edge* e = game.app.world->edges[stripEdge];
      const std::optional<gen::SideParking> sp = e ? gen::sideParking(*e, -1) : std::nullopt;
      CHECK(e && sp, "started again: the street has its strip");
      size_t n = 0;
      if (e && sp) {
        PolyProjection pr;
        for (const auto& c : drawnCars(tiles)) {
          projectOnPolyline(e->pl, c[0], c[2], pr);
          if (pr.s > 0.2 && pr.s < e->len - 0.2 && -pr.off > sp->inner - 0.1 && -pr.off < sp->outer + 0.1) n++;
        }
      }
      CHECK(n == stripCars, "started again: the strip's cars are drawn: %zu (were %zu)", n, stripCars);
    }
    std::printf("%s", game.app.patches->reportText().c_str());
    CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "nothing of the patch is lost");
    game.settings.editorSave = "download+server";
  }
  forgetDevice();
  if (failures) {
    std::printf("game_parking_drawn_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_parking_drawn_test: ok");
  return 0;
}
