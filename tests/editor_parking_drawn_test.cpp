// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Parking as it is DRAWN (2.6.0, lane s – the user's request 1: "I made a parking area, selected that there should
 * be parked cars, but they did not appear.  Also no parking lines are drawn"), on a small map whose ground slopes:
 *
 *  - the bays of fields as a hand taps them (patch/parking.h): askew, small, turned, either way round – each gets
 *    its bays; a field no bay fits in gets none, and bays along the kerb fit; no two bays overlap;
 *  - a field tapped askew on the slope: the cars are in the tile's PICTURE (the instances of the meshes
 *    "parkedCars"), each standing on the ground under it, and the lines are in the picture (the overlay "pmark"),
 *    each corner a hand's breadth above the ground under it – not only in the tile's lists;
 *  - "Cars parked: All": a car in every bay; with any share at least one car;
 *  - a field too small: the inspector says so and offers a single bay, which then has its lines;
 *  - a road's parking strip (section strip → band "Parking"): cars stand in its bays, drawn, on the road; the strip
 *    taken away again: they go; the map's own cars of a strip that a patch took away go, the others stay;
 *  - the texts in every language.
 */
#include <algorithm>
#include <cmath>
#include <iterator>
#include <fstream>
#include <filesystem>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/area.h"
#include "editor/tools/parking.h"
#include "editor/tools/section.h"
#include "editor_place.h"
#include "i18n/index.h"
#include "patch/parking.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "render/parked.h"
#include "ui/editor/ground.h"
#include "ui/editor/texts.h"
#include "world/cover.h"
#include "world/parked.h"
#include "world/xsection.h"
#include "worldgen/parking.h"

using namespace fs;
using namespace fs::ed;
using dom::El;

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

const int IX = edtest::IX, IZ = edtest::IZ;

/** the ground of the west tile: it rises a metre every 125 m to the east and half a metre every 125 m to the south */
Bytes slopedTile() {
  TileHeader h;
  h.v = 2;
  h.ix = IX;
  h.iz = IZ;
  h.cx = gridStart(h.ix, TILE) + 250;
  h.cz = gridStart(h.iz, TILE) + 250;
  h.yBase = 45;
  h.size = 500;
  h.terrainN = 5;
  h.terrainMin = 50;
  h.terrainScale = 0.04;
  h.coverN = 250;
  std::vector<uint16_t> hgt(25, 0);
  for (int j = 0; j < 5; j++)
    for (int i = 0; i < 5; i++) hgt[static_cast<size_t>(j * 5 + i)] = static_cast<uint16_t>(i * 25 + j * 12);
  SectionList sections;
  sections.emplace_back("hgt", SectionData(SectionArray(hgt)));
  sections.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(250 * 250, COVER_MEADOW))));
  return packTile(h, sections);
}

/** … with three of the map's own cars beside the street: one in a strip on its right, one behind it, one on its left */
std::vector<ParkedCar> ownCars() {
  ParkedCar in, behind, left;
  in.x = 150;
  in.y = 50;
  in.z = 303;
  behind.x = 150;
  behind.y = 50;
  behind.z = 312;
  left.x = 150;
  left.y = 50;
  left.z = 297;
  return {in, behind, left};
}

Task<plat::Response> serve(std::string url) {
  plat::Response res;
  if (url.find("tiles/" + tileKey(IX, IZ) + ".fsb") != std::string::npos) res.body = slopedTile();
  res.status = res.body.empty() ? 404 : 200;
  co_await plat::sleep(0);
  co_return res;
}

/** the map: the street of editor_place.h (from 100, 300 to 300, 300), the sloped tile, the cars drawn as the game draws them */
struct Map {
  std::shared_ptr<edtest::MemoryFiles> files = edtest::mapFiles();
  std::shared_ptr<MapLoader> map;
  std::shared_ptr<patch::PatchSet> set = std::make_shared<patch::PatchSet>();
  std::unique_ptr<TileManager> tiles;
  ParkedCarRenderer parked;
  StripWatch watch;

  Map() {
    map = plat::native::wait(MapLoader::open(files));
    plat::native::wait(patch::attach(map, set));
    plat::native::wait(map->loadAll());
    TileGrid grid;
    grid.x0 = -GRID_OFFSET;
    grid.z0 = -GRID_OFFSET;
    grid.size = TILE;
    grid.has = [](int ix, int iz) { return iz == IZ && ix == IX; };
    tiles = std::make_unique<TileManager>(grid, "http://test/map/");
    tiles->fetch = serve;
    tiles->viewRadius = 300;
    std::shared_ptr<patch::PatchSet> s = set;
    World* world = &map->world;
    // (as Game::editorOwnPatches sets it)
    set->stripCars = [s, world](double cx, double cz, double size, const std::vector<SignPost>& signs, const std::vector<TileObject>& objects, std::vector<ParkedCar>& cars,
                                std::vector<int32_t>& ids) { stripCarsIntoTile(*world, *s, cx, cz, size, signs, objects, cars, ids); };
    tiles->patchTile = [s](UnpackedTile& t) { s->applyTile(t); };
    // (as the game's listener hangs the cars into the tile's picture)
    tiles->onTile([this](LoadedTile& t, bool loaded) {
      if (!loaded) {
        parked.remove(t);
        return;
      }
      auto g = make<Group>();
      g->name = "cars";
      t.group->add(g);
      parked.add(t, g);
    });
    for (int i = 0; i < 200 && tiles->tiles.empty(); i++) {
      tiles->update(250, 250);
      plat::native::wait(plat::sleep(1));
    }
  }
  LoadedTile& west() { return *tiles->tiles.at(tileKey(IX, IZ)); }
  EditorHost host(patch::PatchStore* store) {
    EditorHost h;
    h.tiles = tiles.get();
    h.map = map;
    h.patches = set;
    h.store = store;
    h.game = "2.6.0-test";
    // (as the game: the tiles whose strips' cars are stale are made anew when the network changed)
    h.netChanged = [this] {
      for (const std::string& key : watch.stale(map->world, *set)) tiles->retile(key);
    };
    return h;
  }
  /** where the cars of the tile's PICTURE stand: x, y, z of every instance of a mesh "parkedCars" that is shown */
  std::vector<std::array<double, 3>> drawnCars() {
    std::vector<std::array<double, 3>> out;
    LoadedTile& t = west();
    if (!t.group->visible) return out;
    for (const ObjectPtr& child : t.group->children) {
      if (!child || !child->visible) continue;
      for (const ObjectPtr& part : child->children) {
        const auto mesh = std::dynamic_pointer_cast<InstancedMesh>(part);
        if (!mesh || mesh->name != "parkedCars" || !mesh->visible) continue;
        Matrix4 m;
        for (int i = 0; i < mesh->count; i++) {
          mesh->getMatrixAt(i, m);
          out.push_back({m.elements[12], m.elements[13], m.elements[14]});
        }
      }
    }
    return out;
  }
  /** the corners of the painted lines in the tile's PICTURE: x, y, z in the world, three per triangle */
  std::vector<std::array<double, 3>> drawnPaint() {
    std::vector<std::array<double, 3>> out;
    LoadedTile& t = west();
    for (const auto& o : t.overlays) {
      if (o.first != "pmark" || !o.second || !o.second->visible || !o.second->geometry || !o.second->geometry->index) continue;
      // (it hangs in the tile's picture)
      if (std::find(t.group->children.begin(), t.group->children.end(), ObjectPtr(o.second)) == t.group->children.end()) continue;
      const BufferGeometry& g = *o.second->geometry;
      const BufferAttribute& p = *g.position();
      for (size_t i = 0; i < g.index->length(); i++) {
        const size_t k = static_cast<size_t>(g.index->at(i));
        out.push_back({o.second->position.x + p.at(k * 3) * o.second->scale.x, o.second->position.y + p.at(k * 3 + 1) * o.second->scale.y, o.second->position.z + p.at(k * 3 + 2) * o.second->scale.z});
      }
    }
    return out;
  }
};

bool inBox(const std::vector<double>& ring, double x, double z, double by = 0.5) {
  double x0 = 1e18, z0 = 1e18, x1 = -1e18, z1 = -1e18;
  for (size_t i = 0; i + 1 < ring.size(); i += 2) {
    x0 = std::min(x0, ring[i]);
    x1 = std::max(x1, ring[i]);
    z0 = std::min(z0, ring[i + 1]);
    z1 = std::max(z1, ring[i + 1]);
  }
  return x >= x0 - by && x <= x1 + by && z >= z0 - by && z <= z1 + by;
}

/** a field of `along` × `deep` metres turned by `turn` degrees round (cx, cz), its far side askew by `skew` metres – corners as tapped, to the centimetre */
std::vector<double> tapped(double cx, double cz, double along, double deep, double turn, double skew, bool otherWay = false) {
  const double a = turn * 3.141592653589793 / 180, c = std::cos(a), s = std::sin(a);
  std::vector<std::array<double, 2>> p = {{-along / 2, -deep / 2}, {along / 2, -deep / 2}, {along / 2 + skew * 0.4, deep / 2 + skew}, {-along / 2 + skew * 0.3, deep / 2 - skew * 0.2}};
  if (otherWay) std::reverse(p.begin(), p.end());
  std::vector<double> out;
  for (const auto& q : p) out.insert(out.end(), {std::round((cx + q[0] * c - q[1] * s) * 100) / 100, std::round((cz + q[0] * s + q[1] * c) * 100) / 100});
  return out;
}

// --- the bays of fields tapped by hand ------------------------------------------------------------------------------

void fields() {
  const Json pk = parkingRule("car", 90, false);
  const auto sound = [](const std::vector<double>& ring, const std::vector<patch::ParkBay>& bays, const char* what) {
    bool in = true, apart = true;
    for (size_t i = 0; i < bays.size(); i++) {
      in = in && pointInRing(bays[i].x, bays[i].z, ring);
      for (size_t k = i + 1; k < bays.size(); k++) apart = apart && std::hypot(bays[i].x - bays[k].x, bays[i].z - bays[k].z) > std::min(bays[i].w, bays[k].w) - 0.02;
    }
    CHECK(in && apart, "%s: every bay's middle inside, no two bays on one another", what);
  };
  // 22 × 11 m, turned 17°, its far side askew by 1.5 m: a row of eight along the side it was begun at (it had none)
  const std::vector<double> askew = tapped(120, 160, 22, 11, 17, 1.5);
  const std::vector<patch::ParkBay> a = patch::parkingBays(askew, pk);
  CHECK(a.size() >= 7 && a.size() <= 9, "a field of 22 × 11 m tapped askew: %zu bays", a.size());
  sound(askew, a, "askew");
  // … the same tapped the other way round, and begun at another corner
  const std::vector<patch::ParkBay> b = patch::parkingBays(tapped(120, 160, 22, 11, 17, 1.5, true), pk);
  CHECK(b.size() == a.size(), "tapped the other way round: the same bays (%zu, %zu)", a.size(), b.size());
  std::vector<double> rolled(askew.begin() + 2, askew.end());
  rolled.insert(rolled.end(), askew.begin(), askew.begin() + 2);
  CHECK(patch::parkingBays(rolled, pk).size() == a.size(), "begun at another corner: the same bays");
  // every turn of the field: never empty
  size_t least = 999;
  for (int turn = 0; turn < 360; turn += 7) least = std::min(least, patch::parkingBays(tapped(120, 160, 22, 11, turn, 1.5), pk).size());
  CHECK(least >= 7, "whichever way the field lies: %zu bays at least", least);
  // a small one: 11 × 6 m – four cars side by side
  const std::vector<double> small = tapped(120, 160, 11, 6, 33, 0.4);
  const std::vector<patch::ParkBay> s = patch::parkingBays(small, pk);
  CHECK(s.size() >= 3 && s.size() <= 4, "a field of 11 × 6 m: %zu bays", s.size());
  sound(small, s, "small");
  // rows turned by hand (`dir`): still bays
  Json turned = pk;
  turned.set("dir", Json(1.2));
  const std::vector<patch::ParkBay> t = patch::parkingBays(tapped(120, 160, 30, 24, 17, 1.5), turned);
  CHECK(t.size() >= 6, "the rows turned: %zu bays", t.size());
  sound(tapped(120, 160, 30, 24, 17, 1.5), t, "turned");
  // too small for a bay across (4 m deep): none – but one behind the other they fit
  const std::vector<double> shallow = tapped(120, 160, 14, 4, 33, 0);
  CHECK(patch::parkingBays(shallow, pk).empty(), "14 × 4 m: no bay of 5 m fits");
  CHECK(patch::parkingBays(shallow, parkingRule("car", 0, false)).size() == 2, "… two along it do: %zu", patch::parkingBays(shallow, parkingRule("car", 0, false)).size());
  // the share: at least one car wherever cars were asked for; all of them at 100 %; none at 0
  for (const double q : {0.3, 0.6, 0.9}) {
    int n = 0;
    for (const char f : patch::baysTaken("p-a:1", s, q)) n += f ? 1 : 0;
    CHECK(n >= 1 && n <= static_cast<int>(s.size()), "%zu bays, share %.1f: %d cars", s.size(), q, n);
  }
  int all = 0, none = 0;
  for (const char f : patch::baysTaken("p-a:1", a, 1)) all += f ? 1 : 0;
  for (const char f : patch::baysTaken("p-a:1", a, 0)) none += f ? 1 : 0;
  CHECK(all == static_cast<int>(a.size()) && none == 0, "all of them, none of them");
  // a large car park is as it was: rows from its rim
  const std::vector<double> big = {40, 100, 100, 100, 100, 130, 40, 130};
  CHECK(patch::parkingBays(big, pk).size() == 72, "60 × 30 m: three rows of 24 (%zu)", patch::parkingBays(big, pk).size());
}

// --- drawn: the cars and the lines of a field on the slope -----------------------------------------------------------

void drawn() {
  edtest::forgetDevice();
  patch::PatchStore store;
  Map m;
  CHECK(m.tiles->tiles.size() == 1, "the tile is there");
  if (m.tiles->tiles.empty()) return;
  Editor ed(m.host(&store));
  CHECK(m.drawnCars().empty() && m.drawnPaint().empty(), "nothing parked, nothing painted before");
  CHECK(std::abs(m.tiles->heightAt(125, 0.01) - 51) < 0.05 && std::abs(m.tiles->heightAt(250, 250) - 53) < 0.05, "the ground slopes: %.2f, %.2f", m.tiles->heightAt(125, 0.01), m.tiles->heightAt(250, 250));
  const std::vector<double> field = tapped(180, 140, 22, 11, 17, 1.5);
  Json rule = Json::makeObject();
  Json pk = parkingRule("car", 90, false);
  pk.set("q", Json(1));
  rule.set("parking", pk);
  CHECK(ed.addArea(field, rule) && ed.selected && ed.selected->kind == "area", "the field made");
  const size_t bays = patch::parkingBays(field, pk).size();
  // the cars: in the picture, one per bay, each on the ground under it
  const std::vector<std::array<double, 3>> cars = m.drawnCars();
  CHECK(bays >= 7 && cars.size() == bays, "\"All\": a car drawn in each of the %zu bays: %zu", bays, cars.size());
  double worst = 0;
  bool inField = true;
  for (const auto& c : cars) {
    worst = std::max(worst, std::abs(c[1] - m.tiles->heightAt(c[0], c[2])));
    inField = inField && pointInRing(c[0], c[2], field);
  }
  CHECK(inField, "each in the field");
  CHECK(worst < 0.03, "each on the ground under it (%.3f m off at most; the ground there is at %.2f m)", worst, cars.empty() ? 0 : m.tiles->heightAt(cars[0][0], cars[0][2]));
  // the lines: in the picture, in the field, a hand's breadth above the ground
  const std::vector<std::array<double, 3>> paint = m.drawnPaint();
  // (a bay's three lines of 5 m in pieces of 1.5 m at most: about 11 pieces of two triangles)
  CHECK(paint.size() / 3 >= bays * 16, "its lines drawn: %zu triangles for %zu bays", paint.size() / 3, bays);
  double low = 1e9, high = -1e9;
  bool near = true;
  for (const auto& p : paint) {
    const double above = p[1] - m.tiles->heightAt(p[0], p[2]);
    low = std::min(low, above);
    high = std::max(high, above);
    near = near && inBox(field, p[0], p[2]);
  }
  CHECK(near, "all of it at the field");
  CHECK(low > 0.015 && high < 0.07, "above the ground, not under it and not in the air: %.3f … %.3f m", low, high);
  {
    const LoadedTile& t = m.west();
    const double cell = t.header.size / t.header.coverN;
    const int i = static_cast<int>(std::floor((180 - (t.header.cx - t.header.size / 2)) / cell)), j = static_cast<int>(std::floor((140 - (t.header.cz - t.header.size / 2)) / cell));
    CHECK(t.cover[static_cast<size_t>(j * t.header.coverN + i)] == COVER_ASPHALT, "the ground under it asphalt");
  }
  // fewer cars: at least one, drawn
  CHECK(ed.setParking("q", Json(0.3)), "few cars");
  const size_t few = m.drawnCars().size();
  CHECK(few >= 1 && few < bays, "few: %zu of %zu drawn", few, bays);
  CHECK(ed.setParking("lines", Json(false)) && m.drawnPaint().empty(), "no lines: none drawn");
  CHECK(ed.undo() && !m.drawnPaint().empty(), "undone: the lines drawn again");
  CHECK(ed.undo() && m.drawnCars().size() == bays, "undone: all cars again");
  CHECK(ed.undo() && m.drawnCars().empty() && m.drawnPaint().empty(), "the field undone: nothing drawn");
  CHECK(ed.redo() && m.drawnCars().size() == bays && !m.drawnPaint().empty(), "and again");
}

// --- a field too small: it says so ------------------------------------------------------------------------------------

void tooSmall() {
  edtest::forgetDevice();
  patch::PatchStore store;
  Map m;
  if (m.tiles->tiles.empty()) return;
  Editor ed(m.host(&store));
  GroundUiHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.redraw = [] {};
  GroundUi ui(h);
  const El panel = dom::el("div");
  dom::body().append(panel);
  ui.parkingPanel(panel);
  panel.querySelector(".ed-park-new").click();
  // 6 × 3.2 m, tapped
  const std::vector<double> field = tapped(300, 120, 6, 3.2, 21, 0.1);
  for (size_t i = 0; i + 1 < field.size(); i += 2) ui.tapped(field[i], 50, field[i + 1]);
  CHECK(ui.finish() && ed.selected && ed.selected->kind == "area", "a field of 6 × 3.2 m made");
  if (!ed.selected) return;
  El insp = dom::el("div");
  ui.areaInspector(insp, *ed.selected);
  const El note = insp.querySelector(".ed-park-small");
  CHECK(note && note.textContent().find("too small") != std::string::npos, "the inspector says that no bay fits: %s", note ? note.textContent().c_str() : "-");
  CHECK(insp.querySelector(".ed-park-try-along") && insp.querySelector(".ed-park-make-one"), "it offers bays along it and a single bay");
  CHECK(m.drawnPaint().empty() && m.drawnCars().empty(), "nothing drawn yet");
  insp.querySelector(".ed-park-make-one").click();
  CHECK(ed.selected && ed.selected->record.at("rule").at("parking").at("one").isBool(), "made a single bay");
  CHECK(m.drawnPaint().size() / 3 >= 8, "its lines drawn: %zu triangles", m.drawnPaint().size() / 3);
  insp = dom::el("div");
  if (ed.selected) ui.areaInspector(insp, *ed.selected);
  CHECK(!insp.querySelector(".ed-park-small"), "nothing to say any more");
  CHECK(ed.setParking("q", Json(1)) && m.drawnCars().size() == 1, "\"All\": a car drawn in it (%zu)", m.drawnCars().size());
  // a field of a size: no word
  ed.addArea(tapped(180, 140, 22, 11, 17, 1.5), [] {
    Json r = Json::makeObject();
    r.set("parking", parkingRule("car", 90, false));
    return r;
  }());
  insp = dom::el("div");
  if (ed.selected) ui.areaInspector(insp, *ed.selected);
  CHECK(insp.querySelector(".ed-park-facts") && !insp.querySelector(".ed-park-small"), "a field with bays says nothing of the kind");
}

// --- a road's parking strip -------------------------------------------------------------------------------------------

void strip() {
  // the cars of a strip as the map's build makes them
  CHECK(std::abs(gen::parkMix01({700, -1, 17}) - gen::parkMix01({700, -1, 17})) == 0 && gen::parkMix01({700, -1, 17}) >= 0 && gen::parkMix01({700, -1, 17}) < 1 &&
            gen::parkMix01({700, -1, 17}) != gen::parkMix01({700, 1, 17}),
        "the same number from the same numbers");
  edtest::forgetDevice();
  patch::PatchStore store;
  Map m;
  if (m.tiles->tiles.empty()) return;
  Editor ed(m.host(&store));
  World& w = m.map->world;
  const Edge* e = w.edges[0];
  CHECK(e && !e->xr, "the street has no parking");
  if (!e) return;
  CHECK(m.drawnCars().empty(), "no car stands there");
  ed.select(edgeThing(*e, 200, 50, 300));
  const bool done = ed.changeRoads([](const Thing& road) {
    Section s = sectionOf(road.record);
    addBand(s, "park", 1);
    return sectionChange(road.record, s);
  });
  CHECK(done, "section strip: a band \"Parking\" on the right");
  plat::native::wait(ed.settled());
  e = w.edges[0];
  CHECK(e && e->xr && e->xr->p && *e->xr->p != PARK_NONE, "the road has the strip");
  if (!e || !e->xr) return;
  const std::optional<gen::SideParking> sp = gen::sideParking(*e, -1);
  CHECK(sp && sp->bays.size() >= 25, "its bays: %zu", sp ? sp->bays.size() : 0);
  const std::vector<std::array<double, 3>> cars = m.drawnCars();
  CHECK(sp && cars.size() >= sp->bays.size() / 3 && cars.size() <= sp->bays.size(), "cars drawn in them: %zu of %zu bays", cars.size(), sp ? sp->bays.size() : 0);
  bool inStrip = true, onRoad = true;
  for (const auto& c : cars) {
    // (the street runs east along z = 300: its right is the side of larger z)
    inStrip = inStrip && sp && c[2] - 300 > sp->inner - 0.01 && c[2] - 300 < sp->outer + 0.01 && c[0] > 100 && c[0] < 300;
    onRoad = onRoad && std::abs(c[1] - 50) < 0.3;
  }
  CHECK(inStrip && onRoad, "each in the strip, on the road");
  bool own = !m.west().data.carIds.empty();
  for (const int32_t id : m.west().data.carIds) own = own && id == patch::ED_PARKING;
  CHECK(own, "none of them a thing to change one by one");
  // the strip taken away again: the cars go
  CHECK(ed.undo(), "undone");
  plat::native::wait(ed.settled());
  CHECK(m.drawnCars().empty(), "the strip gone: no car drawn (%zu)", m.drawnCars().size());
  CHECK(ed.redo(), "again");
  plat::native::wait(ed.settled());
  CHECK(m.drawnCars().size() == cars.size(), "the strip back: the same cars (%zu)", m.drawnCars().size());

  // the map's own cars of a strip a patch took away: gone – those beside the strip stay
  {
    Map plain;
    patch::PatchSet took;
    EdgeJson was;
    was.a = 0;
    was.b = 1;
    was.q = packEdgePoints({100, 50, 300, 200, 50, 300, 300, 50, 300});
    was.lf = was.lb = 1;
    was.lw = 3;
    was.w = 10;
    auto side = std::make_shared<RoadSideJson>();
    side->p = PARK_LANE;
    was.xr = side;
    took.netBase[0] = was;
    const SideLayout lay = sideLayout(was.w / 2, 0, side.get());
    CHECK(lay.park && (*lay.park)[0] < 3.5 && (*lay.park)[1] > 2.5, "the strip the files had: %.1f … %.1f m from the middle", lay.park ? (*lay.park)[0] : 0, lay.park ? (*lay.park)[1] : 0);
    std::vector<ParkedCar> list = ownCars();
    // (the first of them in the middle of that strip, the second well behind it)
    if (lay.park) {
      list[0].z = 300 + ((*lay.park)[0] + (*lay.park)[1]) / 2;
      list[1].z = 300 + (*lay.park)[1] + 7;
    }
    const std::vector<ParkedCar> three = list;
    std::vector<int32_t> ids = {0, 1, 2};
    stripCarsIntoTile(plain.map->world, took, 250, 250, 500, {}, {}, list, ids);
    CHECK(list.size() == 2 && ids.size() == 2 && ids[0] == 1 && ids[1] == 2, "the car of the strip went, the two beside it stay: %zu", list.size());
    // (a strip that is as the files have it keeps its cars)
    patch::PatchSet same;
    EdgeJson asIs = was;
    asIs.w = 6;
    asIs.xr = nullptr;
    same.netBase[0] = asIs;
    list = three;
    ids = {0, 1, 2};
    stripCarsIntoTile(plain.map->world, same, 250, 250, 500, {}, {}, list, ids);
    CHECK(list.size() == 3, "a road without a strip then and now: every car stays");
  }
}

/** every language's texts read from web/lang/editor (the program has only English until one is fetched); false: the files are not here */
bool allLanguages() {
  const std::string dir = "web/lang/editor/";
  if (!std::filesystem::exists(dir + "en.json")) return false;
  for (const LangInfo& l : LANGS) {
    std::ifstream in(dir + l.code + ".json");
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(putTexts(l.code, json), "the texts of %s", l.code.c_str());
  }
  return true;
}

void words() {
  if (!allLanguages()) return;
  for (const char* key : {"ed.s26.park.small", "ed.s26.park.one"}) {
    for (const LangInfo& l : LANGS) {
      const std::string v = text(key, l.code);
      CHECK(!v.empty() && v != key && (l.code == "en" || v != text(key, "en")), "%s in %s", key, l.code.c_str());
    }
  }
}

}  // namespace

int main() {
  fields();
  drawn();
  tooSmall();
  strip();
  words();
  if (failures) {
    std::printf("editor_parking_drawn_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_parking_drawn_test: ok\n");
  return 0;
}
