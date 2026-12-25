// LINK: ui game sim render i18n audio input engine world core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The spot on the road in front of a house (game/address.h findRoadSpot) and the connected road
 * network (mainNetwork) – on a small made-up network, without the real map: a loop of four streets
 * with a private road leading off it.
 *
 * The search in the house numbers, the names compared as people type them and the address file are
 * game_address_test.cpp's (also without the map); the same road-spot checks on the houses of the
 * real map are there too (they run in CI).  These are the first draft's tests/address_test.cpp cases
 * that need no map: they run everywhere.
 *
 * Origin: tests/game/address.test.ts @ v1.7.7
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <unordered_set>

#include "core/geom.h"
#include "game/address.h"
#include "game/spawnplace.h"
#include "ui/onlinesearch.h"
#include "tests/sim_roads.h"
#include "world/lanes.h"
#include "world/types.h"

using namespace fs;

namespace {

/** the edge whose carriageway (x, z) lies on – the nearest of those one may drive on (null: none) */
const Edge* carriageway(World& world, double x, double z) {
  const Edge* best = nullptr;
  double bd = 1e9;
  PolyProjection proj;
  world.edgesInBox(x - 12, z - 12, x + 12, z + 12, [&](Edge& e) {
    projectOnPolyline(e.pl, x, z, proj);
    const double d = std::sqrt(proj.d2);
    if (LaneGraph::drivable(e, false) && d <= e.width / 2 + 0.05 && d < bd) {
      bd = d;
      best = &e;
    }
  });
  return best;
}

/** how well the heading `yaw` follows the road `e` at the point nearest to (x, z): ±1 along it, 0 across */
double along(const Edge& e, double x, double z, double yaw) {
  PolyProjection proj;
  projectOnPolyline(e.pl, x, z, proj);
  const size_t i0 = static_cast<size_t>(std::min(static_cast<int>(e.pl.cum.size()) - 2, std::max(0, proj.seg)));
  const double tx = e.pl.pts[i0 * 3 + 3] - e.pl.pts[i0 * 3];
  const double tz = e.pl.pts[i0 * 3 + 5] - e.pl.pts[i0 * 3 + 2];
  return (-std::sin(yaw) * tx - std::cos(yaw) * tz) / std::hypot(tx, tz);
}

}  // namespace

int main() {
  // a loop of four streets, 240 m a side, and a private road leading west from its corner (0, 0)
  using roads::Road3;
  roads::Net net = roads::makeNet3({{0, 0, 0}, {240, 0, 0}, {240, 0, 240}, {0, 0, 240}, {-200, 0, 0}},
                                   {Road3{.a = 0, .b = 1, .name = "Hauptstraße", .flags = EF_URBAN}, Road3{.a = 1, .b = 2, .name = "Seitenweg", .flags = EF_URBAN},
                                    Road3{.a = 2, .b = 3, .name = "Ringweg", .flags = EF_URBAN}, Road3{.a = 3, .b = 0, .name = "Parkweg", .flags = EF_URBAN},
                                    Road3{.a = 0, .b = 4, .cls = SERVICE, .name = "Werkstattweg", .flags = EF_URBAN}});
  net.json.edges[4].ac = ACCESS_PRIVATE;
  SpawnJson home;
  home.name = "Baunatal";
  home.x = 120;
  home.z = 0;
  home.kind = "street";
  net.json.spawns.push_back(home);
  World world(net.json);
  LaneGraph graph(world);
  const int privateRoad = 4;

  // ---- the connected network: the lanes one can reach from the town centre and get back from
  const std::unordered_set<int> main = mainNetwork(world, graph);
  const auto usable = [&main](const Lane& l) { return main.count(l.id) > 0; };
  {
    int all = 0;
    for (Lane* l : graph.lanes) {
      if (!l) continue;
      all++;
      // the private road is never part of it (it may not be driven on at all)
      if (l->edge->id == privateRoad) assert(!usable(*l));
      // the four streets of the loop are, both ways
      else assert(usable(*l));
    }
    assert(static_cast<int>(main.size()) <= all && !main.empty());
  }

  // ---- every house can be driven up to: on the carriageway of a road one may use, along it, clear of
  // the junctions, the house on the right, near the house – on the street of the house's name
  struct Case {
    const char* what;
    double hx, hz;
    const char* street;
  };
  const Case cases[] = {
      {"Hauptstraße 10", 80, -14, "Hauptstraße"},
      {"Hauptstraße 3", 150, 14, "Hauptstraße"},
      {"Seitenweg 5", 254, 120, "Seitenweg"},
      {"Seitenweg 6", 226, 90, "Seitenweg"},
      {"Parkweg 1", 12, 200, "Parkweg"},
  };
  for (const Case& c : cases) {
    const std::optional<SpawnJson> spot = findRoadSpot(world, graph, c.hx, c.hz, c.street, 220, usable);
    if (!spot) std::fprintf(stderr, "%s: no road\n", c.what);
    assert(spot && spot->kind == "street");
    assert(spot->name == c.street);
    assert(std::hypot(spot->x - c.hx, spot->z - c.hz) < 235);
    const Edge* e = carriageway(world, spot->x, spot->z);
    if (!e) std::fprintf(stderr, "%s: not on a carriageway (%.1f, %.1f)\n", c.what, spot->x, spot->z);
    assert(e && e->name == c.street);
    const double a = along(*e, spot->x, spot->z, spot->yaw);
    if (!(std::fabs(a) > 0.9)) std::fprintf(stderr, "%s: standing across the road (%.2f)\n", c.what, a);
    assert(std::fabs(a) > 0.9);
    // clear of the junctions: not within their areas at the ends of the street
    PolyProjection proj;
    projectOnPolyline(e->pl, spot->x, spot->z, proj);
    assert(proj.s > e->cutA && proj.s < e->len - e->cutB);
    // the house on the right of the direction of travel (fx, fz): right is (-fz, fx)
    const double fx = -std::sin(spot->yaw), fz = -std::cos(spot->yaw);
    const double side = (c.hx - spot->x) * -fz + (c.hz - spot->z) * fx;
    if (!(side > 0)) std::fprintf(stderr, "%s: the house is on the left\n", c.what);
    assert(side > 0);
  }

  // the street's own name selects that street; no name takes the nearest road
  {
    // (a house 14 m from Seitenweg and 30 m from Hauptstraße)
    const std::optional<SpawnJson> plain = findRoadSpot(world, graph, 226, 30, "", 220, usable);
    const std::optional<SpawnJson> named = findRoadSpot(world, graph, 226, 30, "Hauptstraße", 220, usable);
    assert(plain && plain->name == "Seitenweg");
    assert(named && named->name == "Hauptstraße");
    // (whatever the keyboard made of the name)
    const std::optional<SpawnJson> typed = findRoadSpot(world, graph, 226, 30, "hauptstr.", 220, usable);
    assert(typed && typed->name == "Hauptstraße");
  }

  // a house on the private road: the car is put on a public street instead, never onto that road
  {
    const std::optional<SpawnJson> spot = findRoadSpot(world, graph, -100, 12, "Werkstattweg", 220, usable);
    assert(spot && spot->name != "Werkstattweg");
    const Edge* e = carriageway(world, spot->x, spot->z);
    assert(e && e->id != privateRoad && e->access != ACCESS_PRIVATE);
  }

  // far outside every road's reach: no spot at all
  assert(!findRoadSpot(world, graph, 5000, 5000, "", 220, usable));
  assert(!findRoadSpot(world, graph, 5000, 5000));

  // ---- 3.1.9: Building footprint tap -> exact house address lookup (local AddressIndex + Photon reverse parse)
  {
    Footprints fp;
    // Two neighbouring buildings: Building A [10..26, 10..22] and Building B [30..44, 10..22]
    const std::vector<float> pts = {
        10.f, 10.f, 26.f, 10.f, 26.f, 22.f, 10.f, 22.f,
        30.f, 10.f, 44.f, 10.f, 44.f, 22.f, 30.f, 22.f,
    };
    const std::vector<uint16_t> cnts = {4, 4};
    const std::vector<float> hts = {9.5f, 11.0f};
    fp.set("tile_0_0", &pts, &cnts, &hts);

    const auto hitA = fp.buildingAt(24.5, 16.0);
    assert(hitA && hitA->contains(18.0, 16.0) && !hitA->contains(35.0, 16.0));
    // Finger-tap tolerance just outside wall
    const auto hitEdge = fp.buildingAt(27.0, 16.0, 1.8);
    assert(hitEdge && hitEdge->contains(18.0, 16.0));
    assert(!fp.buildingAt(100.0, 100.0, 1.8));

    AddressJson aj;
    aj.version = 1;
    // House 12 sits inside Building A at (16, 16); House 14 sits in Building B at (31, 16) —
    // tapping near A's east wall (24.5, 16) is geometrically closer to House 14 (6.5 m) than House 12 (8.5 m),
    // yet `insideBuilding` MUST pick House 12 inside Building A!
    aj.streets.push_back(AddressJson::Street{
        .n = "Am Stadtpark",
        .c = "Baunatal",
        .x = 20.0,
        .z = 5.0,
        .h = {std::string("12"), 16.0, 16.0, std::string("14"), 31.0, 16.0},
    });
    const AddressIndex idx(aj);
    const auto byPoly = idx.nearestHouse(24.5, 16.0, 40.0, [&](double hx, double hz) { return hitA->contains(hx, hz); });
    assert(byPoly && byPoly->label == "Am Stadtpark 12, Baunatal" && byPoly->exact);
    const auto byTap = idx.nearestHouse(33.0, 15.0, 25.0);
    assert(byTap && byTap->label == "Am Stadtpark 14, Baunatal");
    assert(!idx.nearestHouse(500.0, 500.0, 40.0));

    // Photon reverse-geocode GeoJSON parser prefers exact house number over closer bare street
    const std::string revJson = R"({
      "features": [
        {"geometry":{"coordinates":[9.41200,51.25500]},"properties":{"street":"Marktplatz","city":"Baunatal"}},
        {"geometry":{"coordinates":[9.41212,51.25505]},"properties":{"street":"Marktplatz","housenumber":"14","postcode":"34225","city":"Baunatal","name":"Rathaus"}}
      ]
    })";
    const auto rev = parsePhotonReverse(revJson, 51.25500, 9.41200, 75.0);
    assert(rev && rev->hasHouseNumber && rev->label == "Rathaus · Marktplatz 14, 34225 Baunatal");
  }

  std::printf("address_test: ok\n");
  return 0;
}
