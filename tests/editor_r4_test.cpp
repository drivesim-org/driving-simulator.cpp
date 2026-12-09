// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Slice R4 (lane B; docs/EDITOR.md 5.5, 5.7, 5.8): pavements, paths, parking areas, the ground's cover.
 *
 *  - the bays of a parking area (patch/parking.h): rows that fit, a single bay, bays for the disabled, the same
 *    cars in every game; what an area puts into a tile's lists;
 *  - a stroke made wide (editor/tools/footpath.h strokeOutline);
 *  - on a small map with a tile whose ground has two paths drawn into it (as ts:paths.ts draws them): a path
 *    found by a place, selected, deleted (its triangles masked, the other path kept), brought back by undo; made
 *    a footway of the network (it joins the street, the people on foot walk it), its width changed;
 *  - a parking area made, changed and undone: the cars in its bays, the ground asphalt, its lines painted, the
 *    signs of disabled bays; a single bay at the street's kerb;
 *  - the ground painted with a finger: the cover raster under the stroke;
 *  - the screen's panels and inspectors (ui/editor/ground.h) pressed.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/area.h"
#include "editor/tools/footpath.h"
#include "editor/tools/parking.h"
#include "editor_place.h"
#include "patch/parking.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "sim/pedestrians.h"
#include "sim/signals.h"
#include "ui/editor/ground.h"
#include "ui/editor/texts.h"
#include "world/cover.h"
#include "world/xsection.h"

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

/** a strip of ground along a line from (x0, z0) to (x1, z1), `w` wide, of a material – as ts:paths.ts addBand draws it */
void strip(std::vector<int16_t>& pos, std::vector<uint16_t>& idx, std::vector<uint8_t>& mat, double cx, double cz, double x0, double z0, double x1, double z1, double w, int m) {
  const double l = std::hypot(x1 - x0, z1 - z0), nx = -(z1 - z0) / l * w / 2, nz = (x1 - x0) / l * w / 2;
  const int k = static_cast<int>(std::ceil(l / 2.5));
  const auto q = [](double v) { return static_cast<int16_t>(std::lround(v)); };
  const uint16_t base = static_cast<uint16_t>(pos.size() / 3);
  for (int i = 0; i <= k; i++) {
    const double x = x0 + (x1 - x0) * i / k, z = z0 + (z1 - z0) * i / k;
    for (const double s : {1.0, -1.0}) {
      pos.insert(pos.end(), {q((x + nx * s - cx) / POS_XZ_SCALE), q(5 / POS_Y_SCALE), q((z + nz * s - cz) / POS_XZ_SCALE)});
      mat.push_back(static_cast<uint8_t>(m));
    }
  }
  for (int i = 0; i < k; i++) {
    const uint16_t a = static_cast<uint16_t>(base + i * 2), b = static_cast<uint16_t>(a + 1), c = static_cast<uint16_t>(a + 3), d = static_cast<uint16_t>(a + 2);
    idx.insert(idx.end(), {a, b, c, a, c, d});
  }
}

/** the west tile: level ground at 50 m, 2 m cover cells (meadow), two paths in its ground: one across to the street, one far off */
Bytes westTile() {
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
  SectionList sections;
  sections.emplace_back("hgt", SectionData(SectionArray(std::vector<uint16_t>(25, 0))));
  sections.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(250 * 250, COVER_MEADOW))));
  std::vector<int16_t> pos;
  std::vector<uint16_t> idx;
  std::vector<uint8_t> mat;
  strip(pos, idx, mat, h.cx, h.cz, 200, 240, 200, 294, 2, GM_PATH);
  strip(pos, idx, mat, h.cx, h.cz, 400, 100, 400, 150, 2, GM_PATH);
  // (the street's pavement-like slabs elsewhere: no path)
  strip(pos, idx, mat, h.cx, h.cz, 50, 400, 90, 400, 2, GM_SIDEWALK);
  sections.emplace_back("ground_pos", SectionData(SectionArray(pos)));
  sections.emplace_back("ground_idx", SectionData(SectionArray(idx)));
  sections.emplace_back("ground_a8", SectionData(SectionArray(mat)));
  return packTile(h, sections);
}

Task<plat::Response> serve(std::string url) {
  plat::Response res;
  if (url.find("tiles/" + tileKey(IX, IZ) + ".fsb") != std::string::npos) res.body = westTile();
  res.status = res.body.empty() ? 404 : 200;
  co_await plat::sleep(0);
  co_return res;
}

/** the map: the street of editor_place.h, the west tile above, the lanes following the roads */
struct Map {
  std::shared_ptr<edtest::MemoryFiles> files = edtest::mapFiles();
  std::shared_ptr<MapLoader> map;
  std::shared_ptr<patch::PatchSet> set = std::make_shared<patch::PatchSet>();
  std::unique_ptr<TileManager> tiles;
  std::unique_ptr<LaneGraph> lanes;

  Map() {
    map = plat::native::wait(MapLoader::open(files));
    plat::native::wait(patch::attach(map, set));
    lanes = std::make_unique<LaneGraph>(map->world);
    LaneGraph* l = lanes.get();
    map->listen(MapListener{[l](const WorldChange& c) {
                              for (Edge* e : c.edges) l->addEdge(*e);
                              for (Node* n : c.nodes) l->completeNode(*n);
                            },
                            [l](const WorldChange& c) {
                              for (Node* n : c.nodes) l->removeNode(*n);
                              for (Edge* e : c.edges) l->removeEdge(*e);
                            }});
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
    tiles->patchTile = [s](UnpackedTile& t) { s->applyTile(t); };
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
    h.game = "2.3.0-test";
    return h;
  }
  /** how many triangles of the tile's own ground are drawn */
  size_t groundTris() {
    LoadedTile& t = west();
    for (const ObjectPtr& c : t.group->children) {
      if (c->name != "ground") continue;
      bool overlay = false;
      for (const auto& o : t.overlays) overlay = overlay || o.second.get() == c.get();
      const auto m = std::dynamic_pointer_cast<Mesh>(c);
      if (!overlay && m && m->geometry && m->geometry->index) return m->geometry->index->length() / 3;
    }
    return 0;
  }
  size_t overlayTris(const std::string& layer) {
    for (const auto& o : west().overlays)
      if (o.first == layer && o.second->geometry && o.second->geometry->index) return o.second->geometry->index->length() / 3;
    return 0;
  }
  int coverAt(double x, double z) {
    const LoadedTile& t = west();
    const double cell = t.header.size / t.header.coverN;
    const int i = static_cast<int>(std::floor((x - (t.header.cx - t.header.size / 2)) / cell)), j = static_cast<int>(std::floor((z - (t.header.cz - t.header.size / 2)) / cell));
    return t.cover[static_cast<size_t>(j * t.header.coverN + i)];
  }
  size_t cars() { return west().data.parkedCars().size(); }
  size_t signsWith(const std::string& plate) {
    size_t n = 0;
    for (const SignPost& s : west().header.signs)
      for (const std::string& p : s.s) n += p == plate ? 1 : 0;
    return n;
  }
  const Edge* footway() {
    for (const Edge* e : map->world.allEdges)
      if (e && isFootpath(*e)) return e;
    return nullptr;
  }
};

const std::vector<double> FIELD = {40, 100, 100, 100, 100, 130, 40, 130};

// --- the bays ---------------------------------------------------------------------------------------------------

void bays() {
  Json pk = parkingRule("car", 90, false);
  const std::vector<patch::ParkBay> b = patch::parkingBays(FIELD, pk);
  // 60 m along, 30 m across: a row of 5 m, an aisle of 6, two rows back to back, (no room for a second aisle): 3 rows of 24
  CHECK(b.size() >= 60 && b.size() <= 72, "a car park of 60 × 30 m: %zu bays", b.size());
  bool in = true;
  for (const patch::ParkBay& bay : b) {
    const std::vector<double> c = bay.corners();
    for (size_t i = 0; i < 8; i += 2) in = in && c[i] >= 39.99 && c[i] <= 100.01 && c[i + 1] >= 99.99 && c[i + 1] <= 130.01;
  }
  CHECK(in, "every bay inside the outline");
  CHECK(std::abs(b[0].w - 2.5) < 1e-9 && std::abs(b[0].len - 5) < 1e-9 && b[0].kind == patch::BAY_CAR, "a car's bay is 2.5 × 5 m");
  pk.set("dis", Json(3));
  const std::array<int, 3> n = bayCounts(FIELD, pk);
  CHECK(n[2] == 3 && n[0] > 50, "three bays for the disabled among the cars: %d / %d", n[2], n[0]);
  pk.set("angle", Json(0));
  pk.object.erase("dis");
  const std::vector<patch::ParkBay> along = patch::parkingBays(FIELD, pk);
  CHECK(!along.empty() && along[0].open == 0, "one behind the other: driven into from the side (%zu bays)", along.size());
  pk.set("angle", Json(60));
  CHECK(!patch::parkingBays(FIELD, pk).empty(), "at an angle");
  // a single bay: the outline is the bay
  const std::vector<double> one = {0, 0, 5.75, 0, 5.75, 2.2, 0, 2.2};
  const std::vector<patch::ParkBay> single = patch::parkingBays(one, parkingRule("bus", 0, true));
  CHECK(single.size() == 1 && std::abs(single[0].len - 5.75) < 1e-6 && std::abs(single[0].w - 2.2) < 1e-6 && single[0].kind == patch::BAY_BUS, "a single bay");
  // the same cars everywhere, none in a bus bay, the share kept roughly
  int taken = 0;
  const std::vector<char> flags = patch::baysTaken("p-x:1", b, 0.6);
  for (const char f : flags) taken += f ? 1 : 0;
  CHECK(flags == patch::baysTaken("p-x:1", b, 0.6), "the same each time");
  CHECK(taken == static_cast<int>(std::lround(b.size() * 0.6)), "60 %% taken: %d of %zu", taken, b.size());
  CHECK(!patch::baysTaken("p-x:1", single, 1)[0], "no car in a bus bay");
  // into a tile's lists: cars with ed -1, signs of disabled bays
  std::vector<ParkedCar> cars;
  std::vector<int32_t> ids;
  std::vector<SignPost> signs;
  Json dis = parkingRule("disabled", 90, false);
  dis.set("q", Json(1));
  CHECK(patch::parkingIntoTile("p-x:2", FIELD, dis, 250, 250, 500, cars, ids, signs, [](double, double) { return 50.0; }), "the area lies in the tile");
  CHECK(!cars.empty() && cars.size() == ids.size() && ids[0] == patch::ED_PARKING && std::abs(cars[0].y - 50) < 1e-9, "cars in its bays: %zu", cars.size());
  CHECK(!signs.empty() && signs[0].s.size() == 2 && signs[0].s[0] == "314" && signs[0].s[1] == "1044-10", "the signs of the disabled bays: %zu", signs.size());
  CHECK(!patch::parkingIntoTile("p-x:2", FIELD, dis, 2250, 250, 500, cars, ids, signs, nullptr), "not in another tile");
  // (2.6 fix – the look check saw two cars of a field in each other, one in a tree): no car in another, in a tree or in a thing
  {
    Json full = parkingRule("car", 90, false);
    full.set("q", Json(1));
    const std::vector<patch::ParkBay> bays = patch::parkingBays(FIELD, full);
    std::vector<ParkedCar> all;
    std::vector<int32_t> allIds;
    std::vector<SignPost> none;
    CHECK(bays.size() >= 4 && patch::parkingIntoTile("p-x:3", FIELD, full, 250, 250, 500, all, allIds, none, nullptr), "every bay taken");
    bool apart = true;
    for (size_t i = 0; i < all.size(); i++) {
      std::vector<ParkedCar> others = all;
      others.erase(others.begin() + static_cast<long>(i));
      apart = apart && !patch::carBlocked(all[i].x, all[i].z, all[i].yaw, others, nullptr, nullptr);
    }
    CHECK(all.size() == bays.size() && apart, "a car in each bay, none in another (%zu of %zu)", all.size(), bays.size());
    if (bays.size() >= 4) {
      ParkedCar mapCar;
      mapCar.x = bays[1].x + std::sin(bays[1].yaw) * 0.5;
      mapCar.z = bays[1].z + std::cos(bays[1].yaw) * 0.5;
      mapCar.yaw = bays[1].yaw;
      std::vector<ParkedCar> some{mapCar};
      std::vector<int32_t> someIds;
      const std::vector<float> trees{static_cast<float>(bays[0].x), 50, static_cast<float>(bays[0].z), 0, 1};
      std::vector<TileObject> things(1);
      things[0].k = "bench";
      things[0].x = bays[2].x + 1;
      things[0].z = bays[2].z;
      CHECK(patch::parkingIntoTile("p-x:3", FIELD, full, 250, 250, 500, some, someIds, none, nullptr, &trees, &things) && some.size() == bays.size() - 2,
            "none in the map's car, its tree or its bench: %zu cars (bays %zu)", some.size(), bays.size());
    }
  }
}

void stroke() {
  const std::vector<double> o = strokeOutline({0, 0, 10, 0, 20, 5, 30, 5}, 4);
  CHECK(outlineOk(o), "a stroke's outline is an outline");
  CHECK(pointInRing(10, 1.5, o) && pointInRing(25, 5, o) && pointInRing(-1.5, 0, o) && !pointInRing(10, 3, o) && !pointInRing(15, -4, o), "two metres either side, round ends");
  const std::vector<double> dab = strokeOutline({5, 5}, 2);
  CHECK(outlineOk(dab) && pointInRing(5, 5, dab) && !pointInRing(6.4, 5, dab), "a dab");
}

// --- on the map -----------------------------------------------------------------------------------------------------

void paths() {
  edtest::forgetDevice();
  patch::PatchStore store;
  Map m;
  CHECK(m.tiles->tiles.size() == 1, "the tile is there");
  if (m.tiles->tiles.empty()) return;
  const std::optional<BakedPath> p = bakedPathAt(*m.tiles, &m.map->world, 200.3, 260);
  CHECK(p && p->material == GM_PATH && std::abs(p->width - 2) < 0.25 && p->length() > 50 && p->length() < 56, "the path across to the street: %s, %.1f m wide, %.1f m long",
        p ? "found" : "none", p ? p->width : 0, p ? p->length() : 0);
  if (p) {
    const double z0 = std::min(p->line[1], p->line[p->line.size() - 1]), z1 = std::max(p->line[1], p->line[p->line.size() - 1]);
    CHECK(z0 < 241 && z1 > 293 && std::abs(p->line[0] - 200) < 0.2, "followed to both its ends: %.1f … %.1f", z0, z1);
  }
  CHECK(!bakedPathAt(*m.tiles, &m.map->world, 120, 200) && !bakedPathAt(*m.tiles, &m.map->world, 70, 400), "none on the bare ground, none on slabs");

  Editor ed(m.host(&store));
  const size_t all = m.groundTris();
  CHECK(ed.selectPathAt(200, 270) && ed.selected && ed.selected->kind == "path" && ed.selected->editable(), "a path selected");
  CHECK(ed.removePath(), "deleted");
  const size_t after = m.groundTris();
  // (the strip of 54 m: 22 pieces of two triangles; the other path and the slabs stay)
  CHECK(after < all && all - after >= 40 && all - after <= 46, "its triangles masked: %zu → %zu", all, after);
  CHECK(!ed.selectPathAt(200, 270) && ed.selectPathAt(400, 120), "it is not found again – the other one is");
  CHECK(ed.undo() && m.groundTris() == all, "back with undo: %zu", m.groundTris());
  CHECK(ed.redo() && m.groundTris() == after, "and gone again");
  CHECK(ed.undo(), "back again");
  // … made a footway of the network
  const size_t edges = m.map->world.allEdges.size();
  CHECK(ed.selectPathAt(200, 270), "selected again");
  std::string why;
  CHECK(ed.replacePath(&why), "made a footway: %s", why.c_str());
  plat::native::wait(ed.settled());
  const Step& step = ed.session.steps[ed.session.cursor - 1];
  CHECK(!step.ops.empty() && step.ops[0].op == "del" && step.ops[0].t.k == "path", "one step: the path of the ground goes …");
  bool added = false;
  for (const patch::Op& o : step.ops)
    if (o.op == "add" && o.k == "edge") added = added || (patch::memberAt(o.v, "xl.wm").asNum() == GM_PATH && o.v.at("no").asNum() == NO_ALL);
  CHECK(added, "… and a footway of its material comes");
  CHECK(m.groundTris() == after, "the strip masked");
  const Edge* f = m.footway();
  CHECK(f && std::abs(footpathWidth(*f) - 2) < 0.05 && footpathMaterial(*f) == GM_PATH, "the footway in the world: %.2f m", f ? footpathWidth(*f) : 0);
  CHECK(m.map->world.allEdges.size() >= edges + 2, "it joins the street (the street cut there): %zu → %zu roads", edges, m.map->world.allEdges.size());
  if (f) {
    bool joined = false;
    for (const Node* n : {f->a, f->b}) joined = joined || n->arms.size() >= 3;
    CHECK(joined, "a junction of three where it meets the street");
    // the people on foot walk it
    SignalSystem signals(m.map->world.signals);
    Crowd crowd(m.map->world, signals);
    Walker* w = crowd.add(*const_cast<Edge*>(f), 1, f->len / 2, 1);
    CHECK(w != nullptr, "somebody put on its pavement");
    // its width changed
    PolySample s;
    samplePolyline(f->pl, f->len / 2, s);
    ed.select(edgeThing(*f, s.x, s.y, s.z));
    CHECK(ed.setFootpaths(3.5, std::nullopt), "made wider");
    plat::native::wait(ed.settled());
    const Edge* g = m.footway();
    CHECK(g && std::abs(footpathWidth(*g) - 3.5) < 0.05, "3.5 m now: %.2f", g ? footpathWidth(*g) : 0);
    if (g) {
      samplePolyline(g->pl, g->len / 2, s);
      ed.select(edgeThing(*g, s.x, s.y, s.z));
      CHECK(ed.setFootpaths(std::nullopt, GM_ASPHALT_OLD), "asphalt");
      plat::native::wait(ed.settled());
      CHECK(m.footway() && footpathMaterial(*m.footway()) == GM_ASPHALT_OLD && m.footway()->surf == SURF_ASPHALT, "of asphalt now");
    }
  }
  // a new footway drawn anywhere
  CHECK(ed.addFootpath({150, 150, 150, 200, 180, 220}, 3, GM_SETT, &why), "a new footway: %s", why.c_str());
  plat::native::wait(ed.settled());
  int ways = 0;
  for (const Edge* e : m.map->world.allEdges) ways += e && isFootpath(*e) ? 1 : 0;
  CHECK(ways >= 2, "two footways now: %d", ways);
  // all of it undone
  while (ed.undo()) plat::native::wait(ed.settled());
  int left = 0;
  for (const Edge* e : m.map->world.allEdges) left += e && isFootpath(*e) ? 1 : 0;
  CHECK(left == 0, "undone: no footway (%d left, %zu roads, %zu steps in force)", left, m.map->world.allEdges.size(), ed.session.cursor);
  bool pathOp = false;
  for (size_t i = 0; i < ed.session.cursor; i++)
    for (const patch::Op& o : ed.session.steps[i].ops) pathOp = pathOp || o.t.k == "path";
  // (the roads made anew forget the footprints of the roads a patch made that are gone again – RoadRegen::forgetGone)
  CHECK(!pathOp && m.groundTris() == all, "undone: the path of the ground back (%zu of %zu triangles drawn)", m.groundTris(), all);
  // a footway laid over the other path masks it where it lies; undone, the ground comes back
  CHECK(ed.addFootpath({400, 95, 400, 155}, 3, GM_PAVING, &why), "a footway over the other path: %s", why.c_str());
  plat::native::wait(ed.settled());
  CHECK(m.groundTris() < all, "the ground under it masked: %zu of %zu", m.groundTris(), all);
  CHECK(ed.undo(), "undone");
  plat::native::wait(ed.settled());
  CHECK(m.groundTris() == all, "the ground back: %zu of %zu", m.groundTris(), all);
  CHECK(!ed.roadRegen() || !ed.roadRegen()->masked(400, 120), "nothing masked there any more");
}

void parking() {
  edtest::forgetDevice();
  patch::PatchStore store;
  Map m;
  if (m.tiles->tiles.empty()) return;
  Editor ed(m.host(&store));
  const size_t cars0 = m.cars();
  CHECK(m.coverAt(70, 115) == COVER_MEADOW, "meadow before");
  Json rule = Json::makeObject();
  rule.set("parking", parkingRule("car", 90, false));
  CHECK(ed.addArea(FIELD, rule) && ed.selected && ed.selected->kind == "area", "a parking area made and selected");
  const size_t cars1 = m.cars();
  CHECK(cars1 > cars0 + 20, "cars in its bays: %zu", cars1 - cars0);
  bool own = true;
  for (size_t i = cars0; i < cars1; i++) own = own && m.west().data.carIds[i] == patch::ED_PARKING;
  CHECK(own, "none of them a thing of its own to change");
  CHECK(m.coverAt(70, 115) == COVER_ASPHALT && m.coverAt(120, 115) == COVER_MEADOW, "the ground asphalt inside, meadow outside");
  CHECK(m.overlayTris("pmark") > 300, "its lines painted: %zu triangles", m.overlayTris("pmark"));
  CHECK(m.set->patches.back().report.back().state == patch::OpState::Applied, "the area applied");
  // changed: bays for the disabled, the cars fewer, no lines
  CHECK(ed.setParking("kind", Json("disabled")), "bays for the disabled");
  CHECK(m.signsWith("1044-10") > 5, "their signs: %zu", m.signsWith("1044-10"));
  CHECK(m.cars() < cars1, "fewer cars in them: %zu", m.cars());
  CHECK(ed.setParking("q", Json(0)) && m.cars() == cars0, "no cars");
  const size_t withLines = m.overlayTris("pmark");
  CHECK(ed.setParking("lines", Json(false)) && m.overlayTris("pmark") < withLines && m.overlayTris("pmark") > 0, "no lines – the wheelchairs stay: %zu", m.overlayTris("pmark"));
  CHECK(ed.undo() && ed.undo() && ed.undo() && m.cars() == cars1 && m.signsWith("1044-10") == 0, "undone to the car park");
  CHECK(ed.undo() && m.cars() == cars0 && m.overlayTris("pmark") == 0 && m.coverAt(70, 115) == COVER_MEADOW, "undone: nothing");
  // a single bay at the street's kerb (the street runs from (100, 300) to (300, 300), 6 m wide)
  const std::vector<double> bay = bayOutline(&m.map->world, 200, 296, "bus", 0);
  double zmax = 0, zmin = 1e9;
  for (size_t i = 1; i < bay.size(); i += 2) {
    zmax = std::max(zmax, bay[i]);
    zmin = std::min(zmin, bay[i]);
  }
  CHECK(bay.size() == 8 && zmax <= 297.01 && zmax - zmin > 3.4 && zmax - zmin < 3.6, "a bus bay along the street, beyond its kerb: %.2f … %.2f", zmin, zmax);
  Json one = Json::makeObject();
  one.set("parking", parkingRule("bus", 0, true));
  CHECK(ed.addArea(bay, one) && m.overlayTris("pmark") > 20, "its word painted: %zu", m.overlayTris("pmark"));
  CHECK(m.signsWith("1010-57") == 1, "its sign");
}

void cover() {
  edtest::forgetDevice();
  patch::PatchStore store;
  Map m;
  if (m.tiles->tiles.empty()) return;
  Editor ed(m.host(&store));
  CHECK(ed.paintCover({20, 450, 60, 450, 80, 460}, 4, "bare"), "a stroke painted");
  CHECK(m.coverAt(40, 450) == COVER_BARE && m.coverAt(79, 459) == COVER_BARE && m.coverAt(40, 456) == COVER_MEADOW, "no grass under the stroke, meadow beside it");
  CHECK(ed.paintCover({30, 470}, 4, "gravel") && m.coverAt(30, 470) == COVER_RAILWAY, "a dab of gravel");
  CHECK(ed.undo() && ed.undo() && m.coverAt(40, 450) == COVER_MEADOW, "undone");
}

void screen() {
  edtest::forgetDevice();
  patch::PatchStore store;
  Map m;
  if (m.tiles->tiles.empty()) return;
  Editor ed(m.host(&store));
  std::unique_ptr<GroundUi> ui;
  int redraws = 0;
  GroundUiHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.redraw = [&] { redraws++; };
  h.areaInspector = [](const El& into, const Thing&) { into.append(dom::el("p", "lane-c", "areas")); };
  ui = std::make_unique<GroundUi>(h);
  const El body = dom::el("div");
  dom::body().append(body);
  // Parking: a new parking area by taps
  ui->parkingPanel(body);
  CHECK(body.querySelector("h3") && body.querySelector("h3").textContent() == "Parking", "the panel Parking");
  CHECK(body.querySelector(".ed-park-new") && body.querySelector(".ed-park-bay"), "new area, single bay");
  body.querySelector(".ed-park-new").click();
  CHECK(ui->tool == "parking", "armed");
  for (size_t i = 0; i + 1 < FIELD.size(); i += 2) ui->tapped(FIELD[i], 50, FIELD[i + 1]);
  const El bar = dom::el("div");
  ui->toolBar(bar);
  CHECK(bar.querySelector(".ed-tool-finish") && !bar.querySelector(".ed-tool-finish").disabled(), "four corners: it can be finished");
  CHECK(ui->outlines().size() == 1 && ui->outlines()[0].closed, "drawn over the picture");
  bar.querySelector(".ed-tool-finish").click();
  CHECK(ui->tool.empty() && ed.selected && ed.selected->kind == "area" && patch::isParking(ed.selected->record.at("rule")), "the parking area made and selected");
  // its inspector
  El insp = dom::el("div");
  ui->areaInspector(insp, *ed.selected);
  CHECK(insp.querySelector(".ed-park-facts") && insp.querySelector(".ed-park-facts").textContent().find("Bays: ") == 0, "how many bays");
  CHECK(insp.querySelector(".ed-park-turn"), "rows the other way");
  const std::string before = jsonText(ed.selected->record.at("rule"));
  insp.querySelector(".ed-park-turn").click();
  CHECK(ed.selected && ed.selected->record.at("rule").at("parking").at("dir").isNumber(), "turned: %s", before.c_str());
  insp = dom::el("div");
  ui->areaInspector(insp, *ed.selected);
  insp.querySelector(".ed-park-dis .ed-more").click();
  CHECK(ed.selected && ed.selected->record.at("rule").at("parking").at("dis").asNum() == 1, "one bay for the disabled");
  // another area: lane C's inspector
  Json plain = Json::makeObject();
  plain.set("zone", Json(30));
  ed.addArea({0, 0, 20, 0, 20, 20, 0, 20}, plain);
  insp = dom::el("div");
  ui->areaInspector(insp, *ed.selected);
  CHECK(insp.querySelector(".lane-c"), "an area of another rule: lane C's inspector");
  // Paths: the inspector of a path of the ground
  CHECK(ed.selectPathAt(200, 260), "a path");
  insp = dom::el("div");
  ui->pathInspector(insp, *ed.selected);
  CHECK(insp.querySelector(".ed-path-facts") && insp.querySelector(".ed-path-facts").textContent().find("Width: 2 m") == 0, "its width and length: %s",
        insp.querySelector(".ed-path-facts") ? insp.querySelector(".ed-path-facts").textContent().c_str() : "-");
  insp.querySelector(".ed-path-delete").click();
  CHECK(!ed.selectPathAt(200, 260), "deleted by its button");
  // a new footpath of the panel
  const El paths = dom::el("div");
  ui->pathsPanel(paths);
  paths.querySelector(".ed-path-new").click();
  CHECK(ui->tool == "path", "drawing a footpath");
  ui->tapped(150, 50, 150);
  ui->tapped(150, 50, 200);
  CHECK(ui->finish(), "made");
  plat::native::wait(ed.settled());
  CHECK(m.footway() != nullptr, "a footway in the world");
  // the ground painted with a finger
  const El ground = dom::el("div");
  ui->groundPanel(ground);
  ground.querySelector(".ed-ground-paint").click();
  CHECK(ui->tool == "paint", "painting");
  CHECK(ui->dragged(0, 20, 50, 450) && ui->dragged(1, 40, 50, 450) && ui->dragged(1, 60, 50, 450), "the drag is the brush's");
  CHECK(ui->outlines().size() == 1, "the stroke over the picture");
  ui->dragged(2, 60, 50, 450);
  CHECK(m.coverAt(40, 450) == COVER_BARE, "painted");
  CHECK(ui->finish() && ui->tool.empty(), "done painting");
  CHECK(redraws > 0, "the screen drawn anew");
}

}  // namespace

int main() {
  bays();
  stroke();
  paths();
  parking();
  cover();
  screen();
  if (failures) {
    std::printf("editor_r4_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_r4_test: ok\n");
  return 0;
}
