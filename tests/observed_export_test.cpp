// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4 (N6): a patch as the facts lists of the map's build (editor/observed.h, `patchtool to-observed`): the attributes
 * of a road as OpenStreetMap's tags of its way, a junction moved, a tree put in, the ground raised, a new house with a
 * door and a balcony, a house of the map made anew and one taken away – and what the lists cannot say left with its
 * reason; lists merged into those a folder already has.
 */
#include <cassert>
#include <cmath>
#include <cstdio>

#include "editor/observed.h"
#include "editor/tools/building.h"
#include "patch/terrain.h"
#include "world/types.h"

using namespace fs;
using namespace fs::ed;

namespace {

int failures = 0;
#define CHECK(cond, ...)                \
  do {                                  \
    if (!(cond)) {                      \
      std::printf("FAIL " __VA_ARGS__); \
      std::printf("\n");                \
      failures++;                       \
    }                                   \
  } while (0)

patch::Op edgeSet(int64_t way, Json v) {
  patch::Op o;
  o.op = "set";
  o.t.k = "edge";
  o.t.n = 7;
  o.t.osm = {way, 11, 12};
  o.v = std::move(v);
  return o;
}

bool hasLeft(const ObservedFiles& f, const std::string& part) {
  for (const std::string& l : f.left)
    if (l.find(part) != std::string::npos) return true;
  return false;
}

}  // namespace

int main() {
  patch::PatchDoc d;
  d.id = "p-observe1";
  d.title = "Lindenstraße";
  {
    Json v = Json::makeObject();
    v.set("n", Json("Lindenstraße"));
    v.set("mf", Json(30));
    v.set("mb", Json(30));
    v.set("z", Json(30));
    v.set("no&4", Json(1));
    v.set("f&16", Json(1));
    v.set("ac", Json(static_cast<int>(ACCESS_DESTINATION)));
    d.ops.push_back(edgeSet(4711, v));  // 0
    Json one = Json::makeObject();
    one.set("mf", Json(50));
    d.ops.push_back(edgeSet(4712, one));  // 1: one direction only
    Json other = Json::makeObject();
    other.set("n", Json("Ahornweg"));
    d.ops.push_back(edgeSet(4711, other));  // 2: the same way, another name
  }
  {
    patch::Op o;  // 3: a junction moved
    o.op = "set";
    o.t.k = "node";
    o.t.osm = {99};
    o.v = Json::makeObject();
    o.v.set("x", Json(102.5));
    o.v.set("z", Json(200));
    o.was = Json::makeObject();
    o.was.set("x", Json(100));
    o.was.set("z", Json(201));
    d.ops.push_back(o);
  }
  {
    patch::Op o;  // 4: a tree
    o.op = "add";
    o.id = "1";
    o.k = "tree";
    o.v = Json::makeObject();
    o.v.set("x", Json(10.123));
    o.v.set("z", Json(20));
    o.v.set("h", Json(12));
    d.ops.push_back(o);
  }
  {
    patch::HeightPatch hp;  // 5: the ground raised on a rectangle of a tile's grid
    hp.tile = "3_4";
    hp.i = 2;
    hp.j = 3;
    hp.w = 2;
    hp.h = 2;
    hp.cm = {10, 20, 30, 40};
    d.ops.push_back(patch::heightOp(hp));
  }
  {
    BuildingSpec n;  // 6: a new house with a door and a balcony
    n.p = {0, 0, 12, 0, 12, 10, 0, 10};
    n.h = storeysHeight(3);
    n.r = 3;
    n.roof = "mansard";
    n.rs = BS_ROOF_TILES;
    n.rc = "#7a4b3a";
    n.st = BS_WALL_BRICK;
    n.door = std::array<double, 4>{0, 6, 1, 2.1};
    n.balc = std::array<double, 4>{2, 6, 2.5, 1.2};
    patch::Op a;
    a.op = "add";
    a.id = "2";
    a.k = "building";
    a.v = specRecord(n);
    a.v.set("tile", Json("3_4"));
    d.ops.push_back(a);
  }
  {
    BuildingSpec s;  // 7, 8: a house of the map made anew (its whole record), then its colour again
    s.p = {50, 50, 60, 50, 60, 58, 50, 58};
    s.h = 6;
    patch::Op o;
    o.op = "set";
    o.t.k = "building";
    o.t.tile = "3_4";
    o.t.n = 5;
    o.t.at = {55, 54, 36};
    o.v = specRecord(s);
    d.ops.push_back(o);
    patch::Op c = o;
    c.v = Json::makeObject();
    c.v.set("wc", Json("#ff0000"));
    d.ops.push_back(c);
    patch::Op del;  // 9: another taken away
    del.op = "del";
    del.t.k = "building";
    del.t.tile = "3_4";
    del.t.n = 6;
    del.t.at = {80, 81, 30};
    d.ops.push_back(del);
  }
  {
    patch::Op g;  // 10: a road's line: the network's structure
    g.op = "geom";
    g.t.k = "edge";
    g.t.osm = {4711};
    g.p = {0, 0, 0, 1, 0, 1};
    d.ops.push_back(g);
    patch::Op c;  // 11: game content
    c.op = "content";
    c.k = "note";
    c.id = "3";
    c.v = Json::makeObject();
    d.ops.push_back(c);
  }
  {
    // (N6, rails) 12: a track of the map cut, 13: a new tram track branching off there with a wire, 14: one on a
    // bridge of its own, 15: a track of the map taken away, 16: a new stop, 17: a new line
    patch::Op cut;
    cut.op = "split";
    cut.id = "4";
    cut.t.k = "rail";
    cut.t.n = 3;
    cut.t.at = {0, 0, 50, 0, 100, 0};
    cut.v = Json::makeObject();
    cut.v.set("s", Json(40));
    d.ops.push_back(cut);
    patch::Op add;
    add.op = "add";
    add.id = "5";
    add.k = "rail";
    add.v = Json::makeObject();
    add.v.set("k", Json(static_cast<int>(RAIL_TRAM)));
    add.v.set("e", Json(1));
    Json p = Json::makeArray();
    for (const double v : {40.0, 150.0, 0.0, 60.0, 150.0, 10.004, 90.0, 151.0, 40.0}) p.push(Json(v));
    add.v.set("p", std::move(p));
    d.ops.push_back(add);
    patch::Op bridge = add;
    bridge.id = "6";
    Json deck = Json::makeArray();
    deck.push(Json(5));
    deck.push(Json(20));
    bridge.v.set("deck", std::move(deck));
    d.ops.push_back(bridge);
    patch::Op del;
    del.op = "del";
    del.t.k = "rail";
    del.t.n = 9;
    del.t.at = {500, 0, 550, 0, 600, 0};
    d.ops.push_back(del);
    patch::Op stop;
    stop.op = "add";
    stop.id = "7";
    stop.k = "stop";
    stop.v = Json::makeObject();
    stop.v.set("name", Json("Am Bahnhof"));
    d.ops.push_back(stop);
    patch::Op line;
    line.op = "add";
    line.id = "8";
    line.k = "line";
    line.v = Json::makeObject();
    line.v.set("ref", Json("E1"));
    d.ops.push_back(line);
  }
  ObservedMap map;
  map.header = [](const std::string& key) -> std::optional<TileHeader> {
    if (key != "3_4") return std::nullopt;
    TileHeader h;
    h.cx = 1750;
    h.cz = 2250;
    h.size = 500;
    h.terrainN = 101;
    return h;
  };
  const ObservedFiles f = toObserved(d, map);
  for (const std::string& l : f.left) std::printf("  left: %s\n", l.c_str());
  // roads
  const Json* roads = f.file("observed-roads.json");
  CHECK(roads && roads->at("ways").at("4711").at("tags").isObject(), "the way's tags");
  if (roads) {
    const Json& t = roads->at("ways").at("4711").at("tags");
    CHECK(t.at("name").asStr() == "Lindenstraße" && t.at("maxspeed").asStr() == "30" && t.at("zone:maxspeed").asStr() == "DE:30" && t.at("hgv").asStr() == "no" &&
              t.at("lit").asStr() == "yes" && t.at("motor_vehicle").asStr() == "destination",
          "name, limit, zone, no lorries, lit, access: %s", t.stringify().c_str());
    CHECK(!roads->at("ways").has("4712"), "a limit for one direction is no tag");
    const Json& n = roads->at("nodes").at("99");
    CHECK(n.isArray() && n.array.size() == 2 && std::abs(n.array[0].asNum() - 2.5) < 1e-9 && std::abs(n.array[1].asNum() + 1) < 1e-9, "the junction's shift");
  }
  CHECK(hasLeft(f, "op 1 set edge") && hasLeft(f, "op 2 set edge: member name"), "one direction's limit and a second name for the same way left");
  // trees
  const Json* trees = f.file("observed-trees.json");
  CHECK(trees && trees->at("trees").array.size() == 1 && std::abs(trees->at("trees").array[0].at("x").asNum() - 10.12) < 1e-9 && trees->at("trees").array[0].at("h").asNum() == 12, "the tree");
  // terrain
  const Json* terrain = f.file("observed-terrain.json");
  CHECK(terrain && terrain->at("changes").array.size() == 1, "the ground's change");
  if (terrain && !terrain->at("changes").array.empty()) {
    const Json& c = terrain->at("changes").array[0];
    CHECK(c.at("at").array[0].asNum() == 1500 + 2 * 5 && c.at("at").array[1].asNum() == 2000 + 3 * 5 && c.at("step").asNum() == 5 && c.at("w").asNum() == 2 && c.at("h").asNum() == 2 &&
              c.at("cm").array.size() == 4 && c.at("cm").array[3].asNum() == 40,
          "where, how far apart, how many, how much: %s", c.stringify().c_str());
  }
  // buildings
  const Json* b = f.file("observed-buildings.json");
  CHECK(b && b->at("add").array.size() == 2 && b->at("removeAt").array.size() == 2, "two houses added (the new one, the one made anew), two of the map's taken out by place");
  if (b && b->at("add").array.size() == 2) {
    const Json& a = b->at("add").array[0];
    CHECK(a.at("id").asStr() == "p-observe1:2" && a.at("roof").asStr() == "hip" && a.at("roofForm").asStr() == "mansard" && a.at("material").asStr() == "brick" &&
              a.at("roofMaterial").asStr() == "tiles" && a.at("pts").array.size() == 4,
          "the new house: %s", a.stringify().c_str());
    const Json& m = b->at("add").array[1];
    CHECK(m.at("wall").asStr() == "#ff0000" && m.at("pts").array[0].array[0].asNum() == 50, "the house made anew with its last colour: %s", m.stringify().c_str());
    CHECK(b->at("removeAt").array[0].at("at").array[0].asNum() == 55 && b->at("removeAt").array[1].at("at").array[0].asNum() == 80, "the map's houses by their places");
  }
  const Json* fac = f.file("observed-facades.json");
  CHECK(fac && fac->at("buildings").array.size() == 1 && fac->at("buildings").array[0].at("id").asStr() == "p-observe1:2", "the new house's walls");
  if (fac && !fac->at("buildings").array.empty()) {
    size_t doors = 0, balconies = 0, windows = 0;
    for (const Json& w : fac->at("buildings").array[0].at("walls").array) {
      doors += w.at("doors").array.size();
      windows += w.at("windows").array.size();
      if (w.at("balconies").isArray()) balconies += w.at("balconies").array.size();
    }
    CHECK(doors >= 1 && balconies >= 2 && windows > 4, "its door, balconies and windows (%zu, %zu, %zu)", doors, balconies, windows);
  }
  CHECK(hasLeft(f, "op 10 geom edge: the network's structure") && hasLeft(f, "op 11 content note"), "the road's line and the note left");
  // (N6, rails) the new track a way of the railway, joined where it meets one; the cut nothing to say; the rest left
  CHECK(roads && roads->at("newWays").isArray() && roads->at("newWays").array.size() == 1, "one new way: the track");
  if (roads && roads->at("newWays").isArray() && !roads->at("newWays").array.empty()) {
    const Json& w = roads->at("newWays").array[0];
    CHECK(w.at("id").asStr() == "obs-p-observe1-5" && w.at("tags").at("railway").asStr() == "tram" && w.at("tags").at("electrified").asStr() == "contact_line" && w.at("connect").isBool() &&
              w.at("pts").array.size() == 3 && w.at("pts").array[1].array[1].asNum() == 10,
          "the tram's track with its wire, joined at its ends, its places x, z: %s", w.stringify().c_str());
  }
  CHECK(hasLeft(f, "op 14 add rail: a track on a bridge") && hasLeft(f, "op 15 del rail: a track of the map") && hasLeft(f, "op 16 add stop: stops and lines") && hasLeft(f, "op 17 add line: stops and lines"),
        "the bridge, the map's track taken away, the stop and the line left");
  CHECK(f.exported == 1 + 1 + 1 + 1 + 1 + 2 + 1 + 2, "what went in (%zu)", f.exported);
  // merged into a list that is there
  if (roads && b) {
    Json had;
    Json::parse(R"({"about":"theirs","ways":{"4711":{"tags":{"surface":"asphalt","name":"Alt"}},"1":{"tags":{"lit":"no"}}}})", had);
    const Json m = mergeObserved("observed-roads.json", had, *roads);
    CHECK(m.at("about").asStr() == "theirs" && m.at("ways").at("1").at("tags").at("lit").asStr() == "no" && m.at("ways").at("4711").at("tags").at("surface").asStr() == "asphalt" &&
              m.at("ways").at("4711").at("tags").at("name").asStr() == "Lindenstraße",
          "merged: %s", m.stringify().c_str());
    Json list;
    Json::parse(R"({"add":[{"id":"p-observe1:2","height":1},{"id":"x"}]})", list);
    const Json m2 = mergeObserved("observed-buildings.json", list, *b);
    CHECK(m2.at("add").array.size() == 3 && m2.at("add").array[0].at("height").asNum() > 1, "an add of the same id replaced");
  }
  if (failures) {
    std::printf("observed_export_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("observed_export_test: ok");
  return 0;
}
