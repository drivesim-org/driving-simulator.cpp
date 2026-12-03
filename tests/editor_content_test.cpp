// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Game content and the rest of the areas (lane C, S7 second part – src/patch/content.*,
 * src/editor/tools/content_edit.cpp, src/ui/editor/gamedata.*, areas.*; docs/EDITOR.md 5.7, 5.8):
 *
 *  - the registry: a station's prices, set routes, road-works sites read out of the patches in use – the later
 *    one holds, a deleted one is none; what the applier says of them; a thing changed folds into one operation;
 *  - prices in the editor: set, changed, "as usual", undone; the station's tile is made anew (its price sign);
 *    the game's price of a fuel is the patch's (world/fixedprices.h);
 *  - set routes: made, named, laid through other places, deleted; one of the game's own switched off or laid
 *    anew; what the game offers (game/routeextra.h);
 *  - a road-works site at an exact place: the place beside the road's middle, the zone made of it
 *    (sim/workssites.h), the other side, the road made anew when a site comes or goes;
 *  - "no grass": the cover raster of a tile in an area that says so – at load and live, and back;
 *  - an area picked by a tap into it and by a tap onto its line; its outline changed – a corner pulled, one
 *    more, one fewer;
 *  - the screen: the panels "Fuel prices" and "Set routes", a road's "Road works exactly here", the outline's
 *    tool with a drag on the picture.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/area.h"
#include "editor_townmap.h"
#include "engine/engine.h"
#include "game/routeextra.h"
#include "patch/content.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "sim/roadevents.h"
#include "sim/workssites.h"
#include "ui/editor/areas.h"
#include "ui/editor/gamedata.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
#include "world/cover.h"
#include "world/fixedprices.h"
#include "world/services.h"

using namespace fs;
using namespace fs::ed;
using dom::El;
using edtest::Place;
using edtest::TownMap;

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

const std::vector<double> SQUARE = {40, 40, 160, 40, 160, 160, 40, 160};

std::shared_ptr<patch::PatchDoc> docOf(const std::string& id, std::vector<patch::Op> ops, const char* built = edtest::BUILT) {
  auto d = std::make_shared<patch::PatchDoc>();
  d->id = id;
  d->base.push_back(patch::Base{"", built, ""});
  d->ops = std::move(ops);
  patch::describe(*d);
  return d;
}

std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

void registry() {
  patch::FuelPriceRule aral;
  aral.osm = "n100";
  aral.x = 10;
  aral.z = 20;
  aral.prices = {{"e5", 1.7994}, {"diesel", 1.659}};
  patch::FuelPriceRule again = aral;
  again.prices = {{"e5", 1.999}};
  patch::FuelPriceRule noId;
  noId.x = 500;
  noId.z = 500;
  noId.prices = {{"e10", 1.5}};
  patch::RouteRule round;
  round.id = "r-town";
  round.name = "Round the town";
  round.points = {{0, 0, "street"}, {200, 0, "street"}, {200, 200, "motorway"}};
  patch::RouteRule off;
  off.id = off.replaces = "hills";
  off.off = true;
  patch::WorksSite site;
  site.x = 150;
  site.z = 301.5;
  site.len = 45;
  patch::PatchSet set;
  set.add(docOf("p-content000000001", {patch::priceOp("c1", aral), patch::priceOp("c2", noId), patch::routeOp("c3", round), patch::worksOp("c4", site)}));
  set.add(docOf("p-content000000002", {patch::priceOp("d1", again), patch::routeOp("d2", off), patch::contentGone("works", "p-content000000001:c4", 150, 301.5), patch::contentGone("route", "p-content000000009:zz", JS_NAN, JS_NAN)}), true);
  patch::Content c;
  CHECK(c.sync(set) && !c.sync(set) && c.version == 1, "read anew only when the set changed");
  CHECK(c.prices.size() == 2 && c.routes.size() == 2 && c.works.empty(), "two stations, two routes, the site deleted: %zu %zu %zu", c.prices.size(), c.routes.size(), c.works.size());
  CHECK(c.price("n100", 10, 20, "e5") == 1.999 && !c.price("n100", 10, 20, "diesel") && c.station("n100", 0, 0)->p == "p-content000000002:d1" && c.station("n100", 0, 0)->mine, "of two prices for a station the later holds");
  CHECK(c.price("", 510, 505, "e10") == 1.5 && !c.price("", 600, 500, "e10") && !c.price("n7", 500, 500, "e5"), "a station without an id is found by its place");
  CHECK(c.route("r-town") && c.route("r-town")->points.size() == 3 && c.route("r-town")->points[2].road == "motorway" && c.route("hills")->off && !c.route("nosuch"), "the routes");
  // the prices are kept in thousandths, the places in centimetres
  CHECK(patch::priceOp("x", aral).v.at("prices").at("e5").number == 1.799 && patch::validRouteId("r-town") && !patch::validRouteId("a") && !patch::validRouteId("no space"), "what is written");
  // what the applier says of them
  WorldChunkJson chunk;
  set.applyNet(chunk, "0_0");
  const patch::Loaded& second = *set.byId("p-content000000002");
  CHECK(set.byId("p-content000000001")->report[0].state == patch::OpState::Applied && second.report[2].state == patch::OpState::Applied && second.report[3].state == patch::OpState::Orphaned, "content is applied; a `del` of nothing is orphaned: %s",
        set.reportText().c_str());
  // a thing changed in one patch is one operation
  std::vector<patch::Op> ops = {patch::worksOp("a1", site), patch::contentGone("works", "p-session00000001:a1", 150, 301.5), patch::worksOp("a2", site)};
  patch::compact(ops);
  CHECK(ops.size() == 1 && ops[0].id == "a2", "written anew folds into one: %zu", ops.size());
}

void prices() {
  edtest::forgetDevice();
  patch::PatchStore store;
  std::string kept;
  {
    Place m;
    Editor ed(m.host(&store));
    const std::string west = tileKey(edtest::IX, edtest::IZ);
    CHECK(!ed.setFuelPrice("n1", 150, 100, "e5", std::nullopt) && !ed.setFuelPrice("n1", 150, 100, "e5", -1.0) && !ed.setFuelPrice("n1", 150, 100, "", 1.5), "nothing to clear; no price; no fuel");
    CHECK(ed.setFuelPrice("n1", 150, 100, "e5", 1.7994) && ed.content().price("n1", 150, 100, "e5") == 1.799, "a price set");
    CHECK(m.told.size() == 2 && m.told[0] == "-" + west && m.told[1] == "+" + west, "the station's tile is made anew (its price sign): %zu", m.told.size());
    CHECK(!ed.setFuelPrice("n1", 150, 100, "e5", 1.799), "the same again is no change");
    CHECK(ed.setFuelPrice("n1", 150, 100, "diesel", 1.659) && ed.content().prices.size() == 1 && ed.content().prices[0].prices.size() == 2, "another fuel: still one entry for the station");
    // the game's price is the patch's
    const std::shared_ptr<patch::PatchSet> set = m.set;
    const auto read = std::make_shared<patch::Content>();
    svc::fixedPriceHook() = [set, read](const std::string& osm, double x, double z, const std::string& fuel) {
      read->sync(*set);
      return read->price(osm, x, z, fuel);
    };
    const double usual = svc::priceAt("n2", 150.0, 100.0, "e5");
    CHECK(svc::priceAt("n1", 150.0, 100.0, "e5") == 1.799 && svc::priceAt("n1", std::nullopt, std::nullopt, "diesel") == 1.659 && usual != 1.799 && svc::priceAt("n1", 150.0, 100.0, "e10") == svc::priceAt("n1", std::nullopt, std::nullopt, "e10"),
          "the price of the game: the one set – other fuels and other stations as ever");
    CHECK(ed.setFuelPrice("n1", 150, 100, "e5", std::nullopt) && !ed.content().price("n1", 150, 100, "e5") && ed.content().price("n1", 150, 100, "diesel") == 1.659, "as usual again");
    CHECK(ed.undo() && ed.content().price("n1", 150, 100, "e5") == 1.799, "undone");
    const std::optional<Finished> f = ed.finish("Prices", false);
    CHECK(f && f->doc->ops.size() == 1 && f->doc->ops[0].op == "content" && f->doc->ops[0].k == "price" && f->doc->ops[0].v.at("osm").str == "n1", "the patch: one operation for the station (%zu)", f ? f->doc->ops.size() : 0);
    kept = f ? f->doc->id : "";
    svc::fixedPriceHook() = nullptr;
  }
  {
    // the game started again has the price; clearing the last fuel of a stored patch's station takes the entry away
    Place m(&store);
    Editor ed(m.host(&store));
    CHECK(ed.content().price("n1", 150, 100, "e5") == 1.799 && ed.content().prices[0].p.rfind(kept, 0) == 0, "kept with the patch");
    CHECK(ed.setFuelPrice("n1", 150, 100, "e5", std::nullopt) && ed.setFuelPrice("n1", 150, 100, "diesel", std::nullopt) && ed.content().prices.empty(), "both fuels as usual: no entry any more");
  }
  edtest::forgetDevice();
}

void routes() {
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  patch::RouteRule r;
  r.name = "  Round\tthe town ";
  r.points = {{0, 100, "street"}};
  CHECK(!ed.putRoute(r), "one place is no route");
  r.points = {{0, 100, "street"}, {200, 100, "street"}, {100, 200, "street"}};
  CHECK(ed.putRoute(r) && ed.content().routes.size() == 1, "a route made");
  const patch::RouteRule made = ed.content().routes[0];
  CHECK(made.name == "Round the town" && made.id.rfind("r-", 0) == 0 && made.id.size() == 12 && made.points.size() == 3 && made.p.rfind(ed.session.id + ":", 0) == 0, "its name cleaned, an id of its own: %s", made.id.c_str());
  // what the game offers
  const std::shared_ptr<patch::PatchSet> set = m.set;
  const auto read = std::make_shared<patch::Content>();
  const auto custom = std::make_shared<CustomRoutes>();
  const auto seen = std::make_shared<uint64_t>(~0ull);
  customRoutesHook() = [set, read, custom, seen]() -> const CustomRoutes* {
    read->sync(*set);
    if (*seen != read->version) {
      *seen = read->version;
      custom->version++;
      custom->list.clear();
      for (const patch::RouteRule& rule : read->routes) {
        CustomRoute c;
        c.preset.id = rule.id;
        for (const patch::RoutePlace& p : rule.points) c.preset.points.push_back(RoutePoint{.x = p.x, .z = p.z, .road = p.road});
        c.name = rule.name;
        c.desc = rule.desc;
        c.replaces = rule.replaces;
        c.off = rule.off;
        custom->list.push_back(std::move(c));
      }
    }
    return custom.get();
  };
  CHECK(routePresets().size() == ROUTE_PRESETS.size() + 1 && routePreset(made.id) && routePreset(made.id)->points.size() == 3 && routeNameOf(made.id) && *routeNameOf(made.id) == "Round the town" && routeDescOf(made.id) && routeDescOf(made.id)->empty(),
        "the game offers it, under its own name: %zu routes", routePresets().size());
  CHECK(!routeNameOf("baunatal") && !routeDescOf("baunatal") && routePreset("baunatal")->points.size() == 5, "the game's own are named by the game's texts");
  // renamed: the same route
  patch::RouteRule renamed = made;
  renamed.name = "Town loop";
  CHECK(ed.putRoute(renamed) && ed.content().routes.size() == 1 && ed.content().routes[0].id == made.id && ed.content().routes[0].p != made.p && *routeNameOf(made.id) == "Town loop", "renamed: written anew under its id");
  patch::RouteRule stale = made;
  CHECK(!ed.putRoute(stale), "the one written before is no more");
  // one of the game's own: not offered; then laid through other places
  patch::RouteRule hills;
  hills.id = hills.replaces = "hills";
  hills.off = true;
  CHECK(ed.putRoute(hills) && routePresets().size() == ROUTE_PRESETS.size() && !routePreset("hills"), "one of the game's switched off: %zu", routePresets().size());
  const std::string offP = ed.content().route("hills")->p;
  CHECK(ed.removeRoute(offP) && routePreset("hills") && routePreset("hills")->points.size() == 4 && !ed.removeRoute(offP), "… and offered again");
  patch::RouteRule laid;
  laid.replaces = "hills";
  laid.points = {{0, 0, "street"}, {100, 100, "street"}};
  CHECK(ed.putRoute(laid) && routePresets().size() == ROUTE_PRESETS.size() + 1 && routePreset("hills")->points.size() == 2 && !routeNameOf("hills"), "laid through other places: the game's id and name, the patch's places");
  // the saved patch: three operations became two
  const std::optional<Finished> f = ed.finish("Routes", false);
  CHECK(f && f->doc->ops.size() == 2, "the patch: the route and the change of the game's (%zu)", f ? f->doc->ops.size() : 0);
  customRoutesHook() = nullptr;
  CHECK(routePresets().size() == ROUTE_PRESETS.size(), "nobody says: the game's own");
  edtest::forgetDevice();
}

void works() {
  edtest::forgetDevice();
  patch::PatchStore store;
  Place m;
  Editor ed(m.host(&store));
  World& w = m.map->world;
  int came = 0;
  m.map->listen(MapListener{[&](const WorldChange& c) { came += static_cast<int>(c.edges.size()); }, [](const WorldChange&) {}});
  // the street runs east along z = 300: south of it (z > 300) is to the right of those who drive a → b
  double x = 200, z = 302.4;
  CHECK(worksPlace(w, x, z, false) && x == 200 && z == 301.5, "a place beside the line, on the side tapped: %.2f %.2f", x, z);
  double fx = 200, fz = 302.4;
  CHECK(worksPlace(w, fx, fz, true) && fz == 298.5, "… and on the other");
  double far = 150, farZ = 330;
  CHECK(!worksPlace(w, far, farZ, false), "no road there");
  CHECK(ed.addWorks(x, z, 45) && ed.content().works.size() == 1 && ed.content().works[0].len == 45, "a site put there");
  plat::native::wait(ed.settled());
  CHECK(came == 1, "the road is made anew: whoever sets up work zones is asked again (%d)", came);
  Edge& road = *w.edges[0];
  const patch::WorksSite site = ed.content().works[0];
  const std::optional<FixedWorks> fixed = worksSiteOn(road, site.x, site.z, site.len, road.width / 2 + 2);
  CHECK(fixed && std::abs(fixed->s - 100) < 0.5 && fixed->side == 1 && fixed->len == 45, "the site on the road: station %.1f, side %d", fixed ? fixed->s : -1, fixed ? fixed->side : 0);
  CHECK(!worksSiteOn(road, 150, 320, 30, road.width / 2 + 2), "a place beside the road is none on it");
  const std::shared_ptr<WorkZone> zone = fixed ? worksAt(road, *m.lanes, *fixed) : nullptr;
  CHECK(zone && std::abs((zone->z0 + zone->z1) / 2 - 100) < 0.5 && std::abs(zone->z1 - zone->z0 - 45) < 1e-6 && zone->side == 1, "its zone: where the site is, as long as it says (%.1f … %.1f)", zone ? zone->z0 : 0, zone ? zone->z1 : 0);
  // near the road's end the zone is moved as far as its taper asks, no further
  const std::optional<FixedWorks> atEnd = worksSiteOn(road, 102, 301.5, 30, 5);
  const std::shared_ptr<WorkZone> endZone = atEnd ? worksAt(road, *m.lanes, *atEnd) : nullptr;
  CHECK(endZone && endZone->z0 >= road.cutA + endZone->taper && endZone->z0 < 60, "a site at the road's end keeps the taper's room: %.1f", endZone ? endZone->z0 : -1);
  // the other side, longer, gone
  CHECK(ed.setWorks(site.p, fx, fz, 60) && ed.content().works.size() == 1 && ed.content().works[0].z == 298.5 && ed.content().works[0].len == 60, "the other side, longer");
  plat::native::wait(ed.settled());
  const std::optional<FixedWorks> other = worksSiteOn(*w.edges[0], fx, fz, 60, 5);
  CHECK(other && other->side == -1 && came == 2, "the lanes b → a now (%d)", came);
  CHECK(!ed.setWorks(site.p, fx, fz, 60), "the site written before is no more");
  CHECK(ed.removeWorks(ed.content().works[0].p) && ed.content().works.empty(), "taken away");
  plat::native::wait(ed.settled());
  CHECK(came == 3, "… and the road asked about once more (%d)", came);
  CHECK(ed.undo() && ed.content().works.size() == 1, "undone");
  plat::native::wait(ed.settled());
  edtest::forgetDevice();
}

void cover() {
  // the applier on a tile's raster: 10 × 10 cells of 50 m, meadow and a strip of lawn
  TileHeader h;
  h.v = 2;
  h.ix = edtest::IX;
  h.iz = edtest::IZ;
  h.cx = gridStart(h.ix, TILE) + 250;
  h.cz = gridStart(h.iz, TILE) + 250;
  h.yBase = 50;
  h.size = 500;
  h.terrainN = 5;
  h.terrainMin = 50;
  h.terrainScale = 0.04;
  h.coverN = 10;
  std::vector<uint8_t> cells(100, COVER_MEADOW), edges(100, 9);
  for (int i = 0; i < 10; i++) cells[static_cast<size_t>(3 * 10 + i)] = COVER_GRASS;
  SectionList sections;
  sections.emplace_back("hgt", SectionData(SectionArray(std::vector<uint16_t>(25, 0))));
  sections.emplace_back("cov", SectionData(SectionArray(cells)));
  sections.emplace_back("cedge", SectionData(SectionArray(edges)));
  UnpackedTile tile = unpackTile(packTile(h, sections));
  const double x0 = h.cx - 250, z0 = h.cz - 250;
  // an area over the cells 2…4 × 2…4 (their middles at 125, 175, 225)
  const std::vector<double> ring = {x0 + 110, z0 + 110, x0 + 240, z0 + 110, x0 + 240, z0 + 240, x0 + 110, z0 + 240};
  patch::Op area;
  area.op = "area";
  area.id = "a1";
  area.p = ring;
  Json::parse("{\"cover\":\"bare\"}", area.rule);
  patch::Op unknown = area;
  unknown.id = "a2";
  Json::parse("{\"cover\":\"lava\"}", unknown.rule);
  auto set = std::make_shared<patch::PatchSet>();
  set->add(docOf("p-cover00000000001", {area, unknown}, edtest::BUILD));
  set->applyTile(tile);
  const std::vector<uint8_t>& c = tile.get("cov")->u8;
  int bare = 0;
  for (size_t i = 0; i < 100; i++) bare += c[i] == COVER_BARE;
  CHECK(c.size() == 200 && bare == 9 && c[33] == COVER_BARE && c[30] == COVER_GRASS && c[11] == COVER_MEADOW && c[133] == COVER_GRASS, "nine cells are bare earth; the raster of the file is kept behind them (%d, %zu)", bare, c.size());
  CHECK(tile.get("cedge")->u8[33] == 0 && tile.get("cedge")->u8[30] == 9 && tile.get("cedge")->u8[133] == 9, "no smooth edge is known for a changed cell");
  CHECK(set->byId("p-cover00000000001")->report[0].state == patch::OpState::Applied && set->byId("p-cover00000000001")->report[1].state != patch::OpState::Applied, "said to be applied – a cover this game does not know is not");
  // the same tile again (made anew): the same; without the area: as the file has it
  set->applyTile(tile);
  int again = 0;
  for (size_t i = 0; i < 100; i++) again += tile.get("cov")->u8[i] == COVER_BARE;
  CHECK(again == 9 && tile.get("cov")->u8.size() == 200, "applied twice is applied once");
  set->remove("p-cover00000000001");
  set->applyTile(tile);
  CHECK(tile.get("cov")->u8 == cells && tile.get("cedge")->u8 == edges, "the area gone: the raster of the file");

  // live: the west tile of the place has four cells of 250 m, all meadow
  edtest::forgetDevice();
  patch::PatchStore store;
  Place m;
  Editor ed(m.host(&store));
  const double cx = m.west().header.cx, cz = m.west().header.cz;
  CHECK(m.tiles->coverAt(cx - 125, cz - 125) == COVER_MEADOW, "meadow before");
  TexturePtr picture;
  for (const ObjectPtr& child : m.west().group->children)
    if (const std::shared_ptr<LOD> lod = std::dynamic_pointer_cast<LOD>(child)) picture = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object)->material->map;
  const std::vector<uint8_t> before = picture ? *picture->data : std::vector<uint8_t>();
  CHECK(ed.addArea({cx - 150, cz - 150, cx - 100, cz - 150, cx - 100, cz - 100, cx - 150, cz - 100}, Json::makeObject()) && ed.setAreaRule("cover", Json("paved")), "an area that says: paved");
  CHECK(m.tiles->coverAt(cx - 125, cz - 125) == COVER_PAVED && m.tiles->coverAt(cx + 125, cz - 125) == COVER_MEADOW && m.west().cover[0] == COVER_PAVED, "the cell whose middle lies in it is paved – at once");
  CHECK(picture && *picture->data != before && (*picture->data)[4] == before[4], "the terrain's picture of the cover follows (that cell's colour, no other)");
  CHECK(ed.setAreaRule("cover", Json("bare")) && m.tiles->coverAt(cx - 125, cz - 125) == COVER_BARE, "no grass: bare earth");
  CHECK(ed.setAreaRule("cover", Json()) && m.tiles->coverAt(cx - 125, cz - 125) == COVER_MEADOW && picture && *picture->data == before, "as the map says again: the meadow, the picture as it was");
  ed.undo();
  CHECK(m.tiles->coverAt(cx - 125, cz - 125) == COVER_BARE, "undone: bare again");
  edtest::forgetDevice();
}

void outlines() {
  edtest::forgetDevice();
  patch::PatchStore store;
  {
    TownMap m;
    Editor ed(m.host(&store));
    World& w = m.map->world;
    CHECK(ed.addArea(SQUARE, Json::makeObject()) && ed.setAreaRule("zone", Json(30)), "an area with a zone");
    plat::native::wait(ed.settled());
    const std::string first = ed.selected->ref.p;
    CHECK(ed.areaAt(100, 100) == first && ed.areaAt(10, 10).empty(), "the area a place lies in");
    // a small one inside it: the smaller is the one meant
    ed.addArea({90, 90, 110, 90, 110, 110, 90, 110}, Json::makeObject());
    const std::string inner = ed.selected->ref.p;
    CHECK(ed.areaAt(100, 100) == inner && ed.areaAt(50, 50) == first, "of two round a place the smaller");
    ed.removeArea();
    ed.selectArea(first);
    int zone = 0;
    for (const Edge* e : w.edges) zone += e && e->zone == 30;
    CHECK(zone == 3, "three roads in the zone: %d", zone);
    // its outline: pulled wide to the east – the street further east has its middle in it now
    CHECK(!ed.setAreaOutline(SQUARE) && !ed.setAreaOutline({0, 0, 1, 0, 1, 1}), "the same outline is no change; too small is none");
    CHECK(ed.setAreaOutline({40, 40, 260, 40, 260, 160, 40, 160}) && ed.selected && ed.selected->kind == "area" && ed.selected->ref.p != first && ed.selected->record.at("rule").at("zone").number == 30, "another outline: written anew with its rules");
    plat::native::wait(ed.settled());
    int wide = 0;
    for (const Edge* e : w.edges) wide += e && e->zone == 30;
    CHECK(wide > zone && ed.areas().size() == 1, "more roads are in the zone now: %d", wide);
    ed.undo();
    plat::native::wait(ed.settled());
    int back = 0;
    for (const Edge* e : w.edges) back += e && e->zone == 30;
    CHECK(back == zone && ed.areas()[0].p == first, "undone: the outline and the roads as before (%d)", back);

    // the tool: corners pulled, one more, one fewer
    ed.selectArea(first);
    AreasHost ah;
    ah.editor = &ed;
    ah.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
    ah.reach = [] { return 4.0; };
    AreasPanel areas(ah);
    CHECK(areas.beginReshape() && areas.reshaping && areas.shape == SQUARE && areas.corner == -1, "the outline in hand");
    CHECK(!areas.dragged(0, 100, 0, 100) && areas.corner == -1, "a drag that begins in the middle is the view's");
    CHECK(areas.dragged(0, 161, 0, 41) && areas.corner == 1 && areas.dragged(1, 200, 0, 30) && areas.shape[2] == 200 && areas.shape[3] == 30, "a corner goes with the finger");
    CHECK(areas.dragged(3, 0, 0, 0) && areas.shape == SQUARE, "broken off: where it was");
    areas.dragged(0, 160, 0, 40);
    areas.dragged(1, 220, 0, 40);
    areas.dragged(2, 220, 0, 40);
    CHECK(areas.shape[2] == 220 && areas.corner == 1, "put down further east");
    // a tap on the line: a corner there; on a corner: in hand; elsewhere: let go
    CHECK(areas.tapped(100, 0, 161.5) && areas.shape.size() == 10 && areas.corner == 3 && areas.shape[6] == 100 && areas.shape[7] == 160, "a tap on the line makes a corner: %zu numbers, corner %d", areas.shape.size(), areas.corner);
    CHECK(areas.tapped(100, 0, 100) && areas.corner == -1 && areas.shape.size() == 10, "a tap elsewhere lets go");
    CHECK(!areas.removeCorner() && areas.tapped(41, 0, 39) && areas.corner == 0 && areas.removeCorner() && areas.shape.size() == 8 && areas.shape[0] == 220, "a corner taken out");
    const std::vector<ShellOutline> drawn = areas.outlines();
    CHECK(drawn.size() == 1 && drawn[0].corners && drawn[0].xz == areas.shape, "only the outline in hand is drawn, with its corners");
    const std::vector<double> shape = areas.shape;
    CHECK(areas.finishReshape() && !areas.reshaping && ed.selected && ed.selected->kind == "area", "finished");
    std::vector<double> now;
    for (const Json& v : ed.selected->record.at("p").array) now.push_back(v.number);
    CHECK(now == shape && ed.areas().size() == 1, "the area has the outline that was made");
    // three corners are left: none can go
    CHECK(areas.beginReshape() && areas.tapped(now[0], 0, now[1]) && areas.removeCorner() && areas.shape.size() == 6 && areas.tapped(areas.shape[0], 0, areas.shape[1]) && !areas.removeCorner(), "an outline keeps three corners");
    areas.cancelReshape();
    CHECK(!areas.reshaping && ed.areas()[0].ring == shape, "cancelled: nothing changed");
    // a tap onto the line of an area selects it
    ed.select(std::nullopt);
    CHECK(!areas.tapped(100, 0, 100) && !ed.selected, "a tap into the middle is not the tool's (the editor looks what stands there)");
    CHECK(areas.tapped(100, 0, 161) && ed.selected && ed.selected->kind == "area", "a tap onto its line selects the area");
    CHECK(!areas.tapped(100, 0, 161), "… which is selected already: the tap goes on to what stands there");
  }
  {
    // a tap onto the bare ground inside an area means the area (the place with tiles: the ground is met)
    Place m;
    Editor ed(m.host(&store));
    CHECK(ed.addArea({300, 150, 400, 150, 400, 250, 300, 250}, Json::makeObject()), "an area on the open ground");
    ed.select(std::nullopt);
    CHECK(ed.tap(Vector3(350, 200, 200), Vector3(0, -1, 0)) && ed.selected && ed.selected->kind == "area", "the ground in it tapped: the area (%s)", ed.selected ? ed.selected->kind.c_str() : "nothing");
    ed.tap(Vector3(450, 200, 200), Vector3(0, -1, 0));
    CHECK(!ed.selected || ed.selected->kind != "area", "the ground outside it: not the area");
  }
  edtest::forgetDevice();
}

void screen() {
  edtest::forgetDevice();
  patch::PatchStore store;
  Place m;
  Editor ed(m.host(&store));
  const El ui = dom::el("div"), canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const std::shared_ptr<Camera> camera = perspectiveCamera(60, 2, 0.1, 3000);
  std::unique_ptr<Shell> shell;
  std::unique_ptr<GameDataPanel> data;
  std::unique_ptr<AreasPanel> areas;
  const std::shared_ptr<patch::PatchSet> set = m.set;
  const auto read = std::make_shared<patch::Content>();
  svc::fixedPriceHook() = [set, read](const std::string& osm, double x, double z, const std::string& fuel) {
    read->sync(*set);
    return read->price(osm, x, z, fuel);
  };
  GameDataHost dh;
  dh.editor = &ed;
  dh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  dh.redraw = [&] {
    if (data->drawing) shell->openPanel("");
    else shell->refresh();
  };
  dh.goTo = [&](double x, double z) { shell->lookAt(x, z); };
  dh.center = [&] { return shell->focus(); };
  dh.stations = [] {
    StationInfo near;
    near.osm = "n1";
    near.name = "ARAL";
    near.x = 150;
    near.z = 100;
    near.fuels = {"e10", "e5", "diesel"};
    StationInfo far = near;
    far.osm = "n2";
    far.name = "";
    far.x = 1650;
    return std::vector<StationInfo>{far, near};
  };
  dh.fuelName = [](const std::string& fuel) { return svc::FUELS->at(fuel).label; };
  dh.price = [](const StationInfo& s, const std::string& fuel) { return svc::priceAt(s.osm, s.x, s.z, fuel); };
  dh.ownRoutes = [] { return std::vector<std::pair<std::string, std::string>>{{"baunatal", "Baunatal"}, {"hills", "Into the hills"}}; };
  dh.routeLength = [](const std::vector<patch::RoutePlace>& places) { return places.size() >= 3 ? 12345.0 : JS_NAN; };
  dh.roadKind = [](double x, double) { return std::string(x > 250 ? "motorway" : "street"); };
  bool shown = true;
  dh.worksShown = [&](double, double) { return shown; };
  data = std::make_unique<GameDataPanel>(dh);
  AreasHost ah;
  ah.editor = &ed;
  ah.t = dh.t;
  ah.redraw = [&] {
    if (areas->drawing || areas->reshaping) shell->openPanel("");
    else shell->refresh();
  };
  ah.reach = [&] { return shell->metresPerPixel() * 22; };
  areas = std::make_unique<AreasPanel>(ah);
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [](double, double) { return 50.0; };
  host.more.push_back(ShellMore{"fuel", "ed.kind.price", [&] { shell->openPanel("prices"); }});
  host.more.push_back(ShellMore{"route", "ed.route.title", [&] { shell->openPanel("routes"); }});
  host.panels["prices"] = [&](const El& into) { data->pricesPanel(into); };
  host.panels["routes"] = [&](const El& into) { data->routesPanel(into); };
  host.inspectors["area"] = [&](const El& into, const Thing& thing) { areas->inspector(into, thing); };
  host.placeTap = [&](double x, double y, double z) { return data->tapped(x, y, z) || areas->tapped(x, y, z); };
  host.placeDrag = [&](int phase, double x, double y, double z) { return areas->dragged(phase, x, y, z); };
  host.toolBar = [&](const El& into) {
    areas->toolBar(into);
    data->toolBar(into);
  };
  host.outlines = [&] {
    std::vector<ShellOutline> all = areas->outlines();
    for (ShellOutline& o : data->outlines()) all.push_back(std::move(o));
    return all;
  };
  host.inspectorExtra = [&](const El& into, const Thing& thing) {
    data->roadExtra(into, thing);
    areas->extra(into, thing);
    data->stationExtra(into, thing, [&] { shell->openPanel("prices"); });
  };
  shell = std::make_unique<Shell>(host);
  shell->open(200, 50, 150);
  shell->view.setTop(true);
  shell->frame(*camera);
  const auto more = [&](const char* key) {
    shell->moreBtn.click();
    const El entry = shell->panel.querySelector(std::string(".ed-more-entry[data-more=\"") + key + "\"]");
    if (entry) entry.click();
    return static_cast<bool>(entry);
  };
  /** where a place on the ground is on the page */
  const auto pageOf = [&](double x, double z) {
    Vector3 p(x, 50, z);
    p.project(*camera);
    return std::array<double, 2>{(p.x + 1) / 2 * 800, (1 - p.y) / 2 * 400};
  };
  const auto pointer = [&](const char* type, double x, double z) {
    const std::array<double, 2> at = pageOf(x, z);
    dom::Event e;
    e.type = type;
    e.clientX = at[0];
    e.clientY = at[1];
    e.pointerId = 1;
    e.pointerType = "touch";
    dom::native::dispatch(std::string(type) == "pointerdown" ? shell->touch : dom::window(), e);
  };

  // --- fuel prices: the stations, the nearest first; a station's sheet ---
  CHECK(more("ed.kind.price") && wordsOf(shell->panel.querySelector("h3")) == "Fuel prices", "More → Fuel prices");
  std::vector<El> stations = shell->panel.querySelectorAll(".ed-price-station");
  CHECK(stations.size() == 2 && wordsOf(stations[0]).find("ARAL · ") == 0 && wordsOf(stations[1]).find("Fuel station · 1.5 km") == 0 && !stations[0].matches(".on"), "the stations, the nearest first: %s | %s", stations.empty() ? "" : wordsOf(stations[0]).c_str(),
        stations.size() > 1 ? wordsOf(stations[1]).c_str() : "");
  stations[0].click();
  CHECK(data->station == "n1" && shell->focus()[0] == 150 && wordsOf(shell->panel.querySelector(".ed-price-name")) == "ARAL" && shell->panel.querySelectorAll(".ed-price-row").size() == 3, "its sheet: a row for every fuel");
  const auto row = [&](const char* fuel) { return shell->panel.querySelector(std::string(".ed-price-row[data-fuel=\"") + fuel + "\"]"); };
  const double usual = svc::priceAt("n1", 150.0, 100.0, "e5");
  CHECK(wordsOf(row("e5").querySelector("label")) == svc::FUELS->at("e5").label && wordsOf(row("e5").querySelector("output")) == toFixed(usual, 3) + " €" && !row("e5").querySelector(".ed-price-usual"), "the fuel's name and its price now: %s",
        wordsOf(row("e5").querySelector("output")).c_str());
  row("e5").querySelector(".ed-price-more10").click();
  row("e5").querySelector(".ed-price-more").click();
  row("e5").querySelector(".ed-price-less").click();
  row("e5").querySelector(".ed-price-less").click();
  CHECK(std::abs(svc::priceAt("n1", 150.0, 100.0, "e5") - (usual + 0.09)) < 1e-9 && wordsOf(row("e5").querySelector("output")) == toFixed(usual + 0.09, 3) + " €" && row("e5").matches(".ed-price-set") && !row("diesel").matches(".ed-price-set"),
        "ten cents up, one up, two down: nine cents more – the game's price follows (%s)", wordsOf(row("e5").querySelector("output")).c_str());
  row("e5").querySelector(".ed-price-usual").click();
  CHECK(svc::priceAt("n1", 150.0, 100.0, "e5") == usual && !row("e5").querySelector(".ed-price-usual") && ed.content().prices.empty(), "as usual again");
  row("diesel").querySelector(".ed-price-less10").click();
  shell->panel.querySelector(".ed-price-back").click();
  stations = shell->panel.querySelectorAll(".ed-price-station");
  CHECK(data->station.empty() && stations.size() == 2 && stations[0].matches(".on") && wordsOf(stations[0]).find("price set") != std::string::npos, "back in the list: the station is marked");
  // a thing tapped at the station: "Fuel prices here"
  shell->openPanel("");
  ed.tap(Vector3(140, 200, 100), Vector3(0, -1, 0));
  CHECK(ed.selected && shell->inspector.querySelector(".ed-price-here"), "something at the station selected: its prices are one tap away");
  shell->inspector.querySelector(".ed-price-here").click();
  CHECK(data->station == "n1" && shell->panel.querySelector(".ed-price-name"), "… the station's sheet");
  shell->openPanel("");
  ed.select(std::nullopt);

  // --- set routes ---
  CHECK(more("ed.route.title") && shell->panel.querySelectorAll(".ed-route-own").size() == 2 && shell->panel.querySelectorAll(".ed-route:not(.ed-route-own)").empty(), "More → Set routes: the game's own");
  shell->panel.querySelector(".ed-route-new").click();
  CHECK(data->drawing && shell->panel.hidden() && !shell->tool.hidden() && wordsOf(shell->tool).find("Tap the places the route passes") == 0 && shell->tool.querySelector(".ed-tool-finish").disabled(), "a new route: the tool's bar");
  pointer("pointerdown", 200, 150);
  pointer("pointerup", 200, 150);
  CHECK(data->places.size() == 1 && std::abs(data->places[0].x - 200) < 1 && std::abs(data->places[0].z - 150) < 1 && data->places[0].road == "street" && !ed.selected, "a tap is a place of the route");
  data->tapped(300, 50, 300);
  data->tapped(300.5, 50, 300);
  CHECK(data->places.size() == 2 && data->places[1].road == "motorway" && wordsOf(shell->tool).find("Places: 2") == 0, "the second; the same place twice is one; on a motorway it says so");
  data->tapped(100, 50, 300);
  shell->tool.querySelector(".ed-tool-back").click();
  CHECK(data->places.size() == 2, "the last place taken back");
  data->tapped(100, 50, 300);
  shell->frame(*camera);
  CHECK(shell->outlineLayer.get("innerHTML").find("<polyline class='on dashed'") != std::string::npos, "the route's line over the picture");
  shell->tool.querySelector(".ed-tool-finish").click();
  CHECK(!data->drawing && shell->tool.hidden() && ed.content().routes.size() == 1 && ed.content().routes[0].name == "Route 1" && ed.content().routes[0].points.size() == 3, "finished: a route of three places, named for now");
  more("ed.route.title");
  El card = shell->panel.querySelector(".ed-route:not(.ed-route-own)");
  CHECK(card && card.querySelector(".ed-route-name").value() == "Route 1" && wordsOf(card.querySelector("small")) == "Places: 3 · 12.3 km", "its card: %s", wordsOf(card.querySelector("small")).c_str());
  card.querySelector(".ed-route-name").value("School run");
  {
    dom::Event e;
    e.type = "change";
    dom::native::dispatch(card.querySelector(".ed-route-name"), e);
  }
  CHECK(ed.content().routes.size() == 1 && ed.content().routes[0].name == "School run" && shell->panel.querySelector(".ed-route-name").value() == "School run", "named");
  // laid through other places: two only – it cannot be driven (says the game)
  shell->panel.querySelector(".ed-route:not(.ed-route-own) .ed-route-relay").click();
  data->tapped(120, 50, 300);
  data->tapped(280, 50, 300);
  shell->tool.querySelector(".ed-tool-finish").click();
  more("ed.route.title");
  card = shell->panel.querySelector(".ed-route:not(.ed-route-own)");
  CHECK(ed.content().routes.size() == 1 && ed.content().routes[0].name == "School run" && ed.content().routes[0].points.size() == 2 && wordsOf(card.querySelector("small")) == "Places: 2 · cannot be driven", "laid anew: its name stays (%s)",
        wordsOf(card.querySelector("small")).c_str());
  // one of the game's: not offered, offered again, laid anew, as in the game
  const auto own = [&](const char* id) { return shell->panel.querySelector(std::string(".ed-route-own[data-own=\"") + id + "\"]"); };
  CHECK(own("hills").querySelector(".ed-route-offered").getAttribute("aria-checked") == "true" && !own("hills").querySelector(".ed-route-asGame"), "a route of the game: offered");
  own("hills").querySelector(".ed-route-offered").click();
  CHECK(ed.content().route("hills") && ed.content().route("hills")->off && own("hills").matches(".ed-route-off") && own("hills").querySelector(".ed-route-offered").getAttribute("aria-checked") == "false" && !own("hills").querySelector(".ed-route-relay"),
        "not offered any more");
  own("hills").querySelector(".ed-route-offered").click();
  CHECK(!ed.content().route("hills") && !own("hills").matches(".ed-route-off"), "offered again: no entry");
  own("hills").querySelector(".ed-route-relay").click();
  CHECK(data->drawing && data->target == "own:hills", "its places are tapped anew");
  data->tapped(120, 50, 300);
  data->tapped(200, 50, 300);
  data->tapped(280, 50, 300);
  data->finishRoute();
  more("ed.route.title");
  CHECK(ed.content().route("hills") && ed.content().route("hills")->replaces == "hills" && ed.content().route("hills")->points.size() == 3 && wordsOf(own("hills").querySelector("small")).find("changed · Places: 3") == 0, "the game's route through other places");
  own("hills").querySelector(".ed-route-asGame").click();
  CHECK(!ed.content().route("hills"), "as in the game again");
  shell->panel.querySelector(".ed-route:not(.ed-route-own) .ed-route-delete").click();
  CHECK(ed.content().routes.empty() && shell->panel.querySelectorAll(".ed-route:not(.ed-route-own)").empty(), "the route deleted");
  shell->openPanel("");

  // --- road works exactly here: the road tapped south of its middle ---
  ed.tap(Vector3(150, 200, 301), Vector3(0, -1, 0));
  CHECK(ed.selected && ed.selected->kind == "edge" && shell->inspector.querySelector(".ed-works-here"), "a road selected: \"Road works exactly here\"");
  shell->inspector.querySelector(".ed-works-here").click();
  plat::native::wait(ed.settled());
  CHECK(ed.content().works.size() == 1 && ed.content().works[0].z == 301.5 && std::abs(ed.content().works[0].x - 150) < 0.5 && ed.content().works[0].len == 30, "a site of 30 m on the side that was tapped");
  El site = shell->inspector.querySelector(".ed-works");
  CHECK(ed.selected && ed.selected->kind == "edge" && site && wordsOf(site.querySelector(".ed-card-title")) == "Road-works site, 30 m" && !site.querySelector(".ed-message"), "the road stays selected; the site's card: %s", wordsOf(site).c_str());
  site.querySelector(".ed-works-longer").click();
  plat::native::wait(ed.settled());
  site = shell->inspector.querySelector(".ed-works");
  CHECK(ed.content().works[0].len == 40 && wordsOf(site.querySelector(".ed-card-title")) == "Road-works site, 40 m", "ten metres longer");
  site.querySelector(".ed-works-side").click();
  plat::native::wait(ed.settled());
  CHECK(ed.content().works.size() == 1 && ed.content().works[0].z == 298.5, "the other side of the road");
  shown = false;
  shell->refresh();
  CHECK(wordsOf(shell->inspector.querySelector(".ed-works .ed-message")).find("Cannot be set up here") == 0, "said where the game can set none up");
  shell->frame(*camera);
  CHECK(shell->outlineLayer.get("innerHTML").find("<circle class='pin on'") != std::string::npos, "the site as a pin over the picture");
  shell->inspector.querySelector(".ed-works .ed-works-delete").click();
  plat::native::wait(ed.settled());
  CHECK(ed.content().works.empty() && !shell->inspector.querySelector(".ed-works"), "taken away");
  shell->changesBtn.click();
  CHECK(wordsOf(shell->panel).find("Added: Road-works site") != std::string::npos && wordsOf(shell->panel).find("Changed: Fuel prices") != std::string::npos && wordsOf(shell->panel).find("Deleted: Set route") != std::string::npos, "the changes are named: %s",
        wordsOf(shell->panel).c_str());
  shell->changesBtn.click();

  // --- an area: the ground, "the area here", its outline pulled on the picture ---
  ed.addArea({150, 90, 250, 90, 250, 200, 150, 200}, Json::makeObject());
  const auto rule = [&](const char* name) { return shell->inspector.querySelector(std::string(".ed-area-rule[data-rule=\"") + name + "\"]"); };
  CHECK(rule("cover") && rule("cover").querySelectorAll(".ed-choice").size() == 6 && wordsOf(rule("cover").querySelector("label")) == "Ground" && wordsOf(rule("cover").querySelectorAll(".ed-choice")[1]) == "No grass (bare earth)", "the row of the ground's cover");
  rule("cover").querySelectorAll(".ed-choice")[1].click();
  CHECK(ed.selected->record.at("rule").at("cover").str == "bare" && rule("cover").querySelectorAll(".ed-choice")[1].matches(".on"), "no grass");
  // a tree stands in the area: its inspector leads to the area
  ed.tap(Vector3(180, 200, 100.2), Vector3(0, -1, 0));
  CHECK(ed.selected && ed.selected->kind == "tree" && shell->inspector.querySelector(".ed-area-here"), "a tree in the area selected: \"The area here\" (%s)", ed.selected ? ed.selected->kind.c_str() : "nothing");
  shell->inspector.querySelector(".ed-area-here").click();
  CHECK(ed.selected && ed.selected->kind == "area", "… selects the area");
  ed.select(std::nullopt);
  ed.tap(Vector3(140, 200, 100), Vector3(0, -1, 0));
  CHECK(ed.selected && !shell->inspector.querySelector(".ed-area-here"), "what stands outside every area has no such entry");
  ed.tap(Vector3(200, 200, 150), Vector3(0, -1, 0));
  CHECK(ed.selected && ed.selected->kind == "area", "the ground in the area tapped: the area");
  shell->inspector.querySelector(".ed-area-reshape").click();
  CHECK(areas->reshaping && !shell->tool.hidden() && wordsOf(shell->tool).find("Drag a corner.") == 0 && shell->tool.querySelector(".ed-area-corner-remove").disabled(), "\"Change the outline\": the tool's bar");
  shell->frame(*camera);
  // a finger pulls the corner at (250, 200) to (270, 220)
  const double yaw = shell->view.yaw, dist = shell->view.dist, vx = shell->view.x, vz = shell->view.z;
  pointer("pointerdown", 250, 200);
  pointer("pointermove", 260, 210);
  pointer("pointermove", 270, 220);
  pointer("pointerup", 270, 220);
  CHECK(areas->corner == 2 && std::abs(areas->shape[4] - 270) < 1 && std::abs(areas->shape[5] - 220) < 1, "the corner went with the finger: %.1f %.1f (corner %d)", areas->shape[4], areas->shape[5], areas->corner);
  CHECK(shell->view.yaw == yaw && shell->view.dist == dist && shell->view.x == vx && shell->view.z == vz, "the view did not move");
  CHECK(!shell->tool.querySelector(".ed-area-corner-remove").disabled(), "the corner in hand can be taken out");
  shell->frame(*camera);
  CHECK(shell->outlineLayer.get("innerHTML").find("<circle class='hand' r='10'") != std::string::npos, "… and is drawn larger");
  // a drag that begins beside every corner moves the view as ever
  pointer("pointerdown", 200, 150);
  pointer("pointermove", 205, 160);
  pointer("pointermove", 210, 170);
  pointer("pointerup", 210, 170);
  CHECK(std::abs(areas->shape[4] - 270) < 1 && (shell->view.x != vx || shell->view.z != vz), "a drag in the middle moves the map");
  shell->frame(*camera);
  // a tap on the line between the first two corners: a corner there
  pointer("pointerdown", 200, 90);
  pointer("pointerup", 200, 90);
  CHECK(areas->shape.size() == 10 && areas->corner == 1 && std::abs(areas->shape[2] - 200) < 1 && std::abs(areas->shape[3] - 90) < 0.01, "a tap on the line: one more corner (%zu numbers)", areas->shape.size());
  shell->tool.querySelector(".ed-area-corner-remove").click();
  CHECK(areas->shape.size() == 8, "taken out again");
  const std::string before = ed.selected->ref.p;
  shell->tool.querySelector(".ed-tool-finish").click();
  CHECK(!areas->reshaping && shell->tool.hidden() && ed.selected && ed.selected->kind == "area" && ed.selected->ref.p != before && std::abs(ed.selected->record.at("p").array[4].number - 270) < 1 &&
            ed.selected->record.at("rule").at("cover").str == "bare",
        "finished: the area with its new outline and its rules");
  svc::fixedPriceHook() = nullptr;
  areas.reset();
  data.reset();
  shell.reset();
  ui.remove();
  canvas.remove();
  edtest::forgetDevice();
}

}  // namespace

int main() {
  registry();
  prices();
  routes();
  works();
  cover();
  outlines();
  screen();
  if (failures) {
    std::printf("editor_content_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_content_test: ok\n");
  return 0;
}
