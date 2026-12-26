// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (the world editor, G3): maps cut into pieces and put together again (patch/mapcut.h, tools/dev/maptool;
 * docs/MAPCUT.md) – on a made-up town of 6 × 3 junctions whose middle lies on x = 0, the edge of two tiles and of two
 * chunks of the network, with lights on each side, a zebra crossing, pavements, places, stops, a bus line, a timed sign:
 *
 *  - the map as it is (no net.bin.gz): numbered anew, the planner's network made from the roads;
 *  - its west and its east half (segments by a box): the three streets over x = 0 cut where they leave the tiles, each
 *    ending at an end of the map; the crossing, the lights, the places, stops and lines on their side; the tiles;
 *  - both halves combined: the ends stitched – one junction of two arms each –, the streets go on, the numbers dense;
 *    the planner's network plans from the west into the east over the seam, and so do the lanes of the loaded map;
 *  - a car driven by the autopilot over the seam, and the traffic: cars that come from one half into the other;
 *  - the plan as the overlap page writes it, read back; a split along a line; a combination where the maps overlap
 *    (who keeps the tiles: first, newer, by hand, a drawn line).
 */
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "core/geom.h"
#include "patch/mapcut.h"
#include "patch/netops.h"
#include "platform/native/native.h"
#include "sim/autodriver.h"
#include "sim/ground.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "tests/town.h"
#include "spatial/far.h"
#include "world/lanes.h"
#include "world/loader.h"
#include "world/mappart.h"
#include "world/netfile.h"
#include "world/routegraph.h"
#include "world/tilefmt.h"
#include "world/worldjson.h"
#include "editor/mapplan.h"
#include "platform/dom.h"
#include "ui/editor/mapsui.h"
#include "ui/editor/texts.h"
#include "ui/worldlayer.h"
#include "world/regions.h"

using namespace fs;

namespace {

int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL ");            \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    } else {                           \
      std::printf("ok   ");            \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
    }                                  \
  } while (0)

class Mem : public MapFiles {
 public:
  std::map<std::string, Bytes> files;
  Task<std::optional<Bytes>> bytes(std::string path) override {
    const auto it = files.find(path);
    if (it == files.end()) co_return std::nullopt;
    Bytes b = it->second;
    if (plat::isGzip(b)) b = plat::gunzip(b);
    co_return b;
  }
};

Bytes text(const std::string& s) { return Bytes(s.begin(), s.end()); }

const double SHIFT = -250;
const char* const BUILT = "2026-11-30T08:00:00.000Z";

/** the town as a map in pieces: its west half in chunk 49_50, its east half in 50_50, a tile on each side */
std::shared_ptr<Mem> townMap(Town& town) {
  TownOptions o;
  o.cols = 6;
  o.rows = 3;
  o.block = 100;
  o.pavement = 2;
  o.lights = {{1, 1}, {4, 1}};
  o.crossings = {TownCrossing{{2, 1, 3, 1}, 0.25, XING_ZEBRA}};
  town = makeTown(o);
  WorldJson& j = town.json;
  for (NodeJson& n : j.nodes) {
    n.x += SHIFT;
    n.z += 100;
  }
  for (EdgeJson& e : j.edges)
    for (size_t k = 0; k + 2 < e.p.size(); k += 3) {
      e.p[k] += SHIFT;
      e.p[k + 2] += 100;
    }
  for (SignalControllerJson& s : j.signals) {
    s.x += SHIFT;
    s.z += 100;
  }
  // (the crossings of the map in one piece travel with their roads in chunks)
  for (const CrossingJson& c : j.crossings) {
    EdgeCrossingJson x = c;
    j.edges[static_cast<size_t>(c.e)].x.push_back(x);
  }
  auto files = std::make_shared<Mem>();
  std::map<std::string, WorldChunkJson> chunks;
  const auto keyOf = [](double x, double z) { return tileKey(gridIndex(x, CHUNK), gridIndex(z, CHUNK)); };
  for (size_t i = 0; i < j.nodes.size(); i++) {
    WorldChunkJson& c = chunks[keyOf(j.nodes[i].x, j.nodes[i].z)];
    c.nodes.emplace_back(static_cast<int>(i), j.nodes[i]);
    if (j.nodes[i].sc >= 0) c.signals.emplace_back(j.nodes[i].sc, j.signals[static_cast<size_t>(j.nodes[i].sc)]);
  }
  for (size_t i = 0; i < j.edges.size(); i++) {
    const EdgeJson& e = j.edges[i];
    const std::string ka = keyOf(j.nodes[static_cast<size_t>(e.a)].x, j.nodes[static_cast<size_t>(e.a)].z);
    const std::string kb = keyOf(j.nodes[static_cast<size_t>(e.b)].x, j.nodes[static_cast<size_t>(e.b)].z);
    chunks[ka].edges.emplace_back(static_cast<int>(i), e);
    if (kb != ka) chunks[kb].edges.emplace_back(static_cast<int>(i), e);
  }
  std::vector<std::pair<int, int>> cells;
  for (const auto& [key, c] : chunks) {
    files->files["w/" + key + ".json.gz"] = gzipBytes(text(jsonText(c)));
    cells.emplace_back(std::atoi(key.c_str()), std::atoi(key.c_str() + key.find('_') + 1));
  }
  MapIndexJson index;
  index.meta.name = "Grenzstadt";
  index.meta.generated = BUILT;
  index.meta.minX = -500;
  index.meta.maxX = 500;
  index.meta.minZ = 0;
  index.meta.maxZ = 500;
  index.meta.tileSize = TILE;
  index.meta.originE = 528000;
  index.meta.originN = 5678000;
  index.meta.attribution = {"test"};
  index.places = {PlaceJson{"Westdorf", "village", -200, 150}, PlaceJson{"Ostdorf", "village", 200, 150}};
  SpawnJson sw;
  sw.name = "West";
  sw.x = -200;
  sw.z = 201.4;
  sw.yaw = -PI / 2;
  sw.kind = "street";
  SpawnJson se = sw;
  se.name = "Ost";
  se.x = 200;
  index.spawns = {sw, se};
  const int tw = gridIndex(-1, TILE), te = gridIndex(1, TILE), tz = gridIndex(150, TILE);
  index.tiles = GridSet::of({{tw, tz}, {te, tz}}).toJSON();
  index.chunks = GridSet::of(cells).toJSON();
  index.nodes = static_cast<int>(j.nodes.size());
  index.edges = static_cast<int>(j.edges.size());
  files->files["map.json"] = text(jsonText(index));
  files->files[tilePath(tileKey(tw, tz))] = text("the west tile");
  files->files[tilePath(tileKey(te, tz))] = text("the east tile");
  // stops on each side, a bus line in the west (along the first row) and one over the seam, a timed sign
  const int w0 = town.street(0, 0, 1, 0) * 2, w1 = town.street(1, 0, 2, 0) * 2, w2 = town.street(2, 0, 3, 0) * 2;
  files->files["stops.json.gz"] = gzipBytes(text(R"({"v":1,"towns":["Westdorf","Ostdorf"],"places":[["West 1",0,128,-200,96],["West 2",0,128,-100,96],["Ost 1",1,128,100,96]],"poles":[[0,-200,96,128],[1,-100,96,128],[2,100,96,128]],"platforms":[]})"));
  files->files["buslines.json.gz"] = gzipBytes(text(std::string(R"({"v":1,"map":")") + BUILT + R"(","places":3,"lines":[{"ref":"1","name":"Bus 1","from":"West 1","to":"West 2","operator":"","colour":"","kind":0,"osm":1,"w":[)" +
                                                    std::to_string(w0) + "," + std::to_string(w1 - w0) + R"(],"st":[0,0,10,1,1,5]},{"ref":"2","name":"Bus 2","from":"West 2","to":"Ost 1","operator":"","colour":"","kind":0,"osm":2,"w":[)" +
                                                    std::to_string(w1) + "," + std::to_string(w2 - w1) + R"(],"st":[1,0,5,2,1,40]}]})"));
  files->files["signs.json.gz"] = gzipBytes(text(std::string(R"({"v":1,"map":")") + BUILT + R"(","tiles":{},"rules":[{"e":)" + std::to_string(town.street(0, 1, 1, 1)) +
                                                 R"(,"d":0,"k":"max","v":30,"w":"Mo-Fr 07:00-17:00"},{"e":)" + std::to_string(town.street(4, 1, 5, 1)) + R"(,"d":0,"k":"max","v":30,"w":"wet"}]})"));
  // the far view: a 100 m grid over both halves, heights 100 m
  FarGround far;
  far.minX = -500;
  far.minZ = 0;
  far.cell = 100;
  far.w = 11;
  far.h = 6;
  far.base = 0;
  far.step = 0.5;
  far.heights.assign(66, 200);
  far.cover.assign(66, 1);
  files->files["far.bin.gz"] = gzipBytes(packFar(far));
  return files;
}

std::shared_ptr<Mem> filesOf(const patch::MapCutResult& r) {
  auto m = std::make_shared<Mem>();
  m->files = r.files;
  return m;
}

patch::MapCutResult cut(std::vector<std::shared_ptr<Mem>> maps, patch::MapPlan plan) {
  std::vector<patch::MapInput> in;
  for (size_t i = 0; i < maps.size(); i++) in.push_back(patch::MapInput{maps[i], "map " + std::to_string(i)});
  patch::MapCutOptions o;
  o.generated = "2026-12-09T10:00:00.000Z";
  patch::MapCutResult r = plat::native::wait(patch::cutMaps(in, plan, o));
  if (!r.ok) std::printf("  (the work failed: %s)\n", r.error.c_str());
  for (const std::string& n : r.notes) std::printf("  note: %s\n", n.c_str());
  return r;
}

patch::MapPlan segmentBox(double x0, double z0, double x1, double z1) {
  patch::MapPlan p;
  p.op = "segment";
  p.inputs = {""};
  p.box = std::array<double, 4>{x0, z0, x1, z1};
  return p;
}

/** every junction and road of a map (all its chunks) */
struct Records {
  std::map<int, NodeJson> nodes;
  std::map<int, EdgeJson> edges;
  std::map<int, SignalControllerJson> signals;
};
Records records(const patch::MapCutResult& r) {
  Records out;
  for (const auto& [path, bytes] : r.files) {
    if (!path.starts_with("w/")) continue;
    WorldChunkJson c;
    if (!jsonParse(jsonTextOf(plat::gunzip(bytes)), c)) continue;
    for (auto& [id, n] : c.nodes) out.nodes[id] = n;
    for (auto& [id, e] : c.edges) out.edges[id] = e;
    for (auto& [id, s] : c.signals) out.signals[id] = s;
  }
  return out;
}

Json docOf(const patch::MapCutResult& r, const std::string& path) {
  Json j;
  const auto it = r.files.find(path);
  if (it != r.files.end()) Json::parse(jsonTextOf(plat::gunzip(it->second)), j);
  return j;
}

NetData netOf(const patch::MapCutResult& r) { return unpackNet(plat::gunzip(r.files.at("net.bin.gz"))); }

/** the way of the road from junction near (x0, z0) to the one near (x1, z1) in the planner's network (-1: none) */
int wayBetween(const NetData& d, double x0, double z0, double x1, double z1) {
  const auto near = [&](uint32_t n, double x, double z) { return std::hypot(d.nodeX[n] - x, d.nodeZ[n] - z) < 1; };
  for (size_t e = 0; e < d.edgeA.size(); e++) {
    if (near(d.edgeA[e], x0, z0) && near(d.edgeB[e], x1, z1)) return static_cast<int>(e * 2);
    if (near(d.edgeB[e], x0, z0) && near(d.edgeA[e], x1, z1)) return static_cast<int>(e * 2 + 1);
  }
  return -1;
}

/** the map opened as the game opens it, every chunk loaded, the lanes following */
struct Opened {
  std::shared_ptr<MapLoader> map;
  std::unique_ptr<LaneGraph> lanes;
};
Opened open(std::shared_ptr<Mem> files) {
  Opened o;
  o.map = plat::native::wait(MapLoader::open(files));
  o.lanes = std::make_unique<LaneGraph>(o.map->world);
  LaneGraph* l = o.lanes.get();
  o.map->listen(MapListener{[l](const WorldChange& ch) {
                              for (Edge* e : ch.edges) l->addEdge(*e);
                              for (Node* n : ch.nodes) l->completeNode(*n);
                            },
                            [l](const WorldChange& ch) {
                              for (Node* n : ch.nodes) l->removeNode(*n);
                              for (Edge* e : ch.edges) l->removeEdge(*e);
                            }});
  plat::native::wait(o.map->loadAll());
  return o;
}

class Flat : public TerrainSource {
 public:
  double heightAt(double, double) override { return 100; }
  int coverAt(double, double) override { return 0; }
};

}  // namespace

int main() {
  Town town;
  std::shared_ptr<Mem> input = townMap(town);

  // ---- the map as it is: numbered anew, the planner's network made from its roads
  patch::MapPlan all;
  all.op = "segment";
  all.inputs = {""};
  const patch::MapCutResult whole = cut({input}, all);
  CHECK(whole.ok, "the whole map put through");
  CHECK(whole.nodes == 18 && whole.edges == 27 && whole.cut == 0 && whole.ends == 0, "18 junctions, 27 roads, nothing cut (%d, %d, %d)", whole.nodes, whole.edges, whole.cut);
  CHECK(whole.chunks == 2 && whole.tiles == 2 && whole.signals == 2, "two chunks, two tiles, two lights (%d, %d, %d)", whole.chunks, whole.tiles, whole.signals);
  CHECK(whole.files.count("net.bin.gz") && whole.files.count("far.bin.gz"), "a net and a far view written");
  {
    const NetData d = netOf(whole);
    const RouteGraph g = routeGraphOfNet(d);
    const int from = wayBetween(d, -250, 200, -150, 200), to = wayBetween(d, 150, 200, 250, 200);
    CHECK(from >= 0 && to >= 0 && quickest(g, from, to).has_value(), "its net plans from the west end to the east end (%d → %d)", from, to);
  }
  std::shared_ptr<Mem> base = filesOf(whole);

  // ---- the west and the east half
  const patch::MapCutResult west = cut({base}, segmentBox(-500, 0, 0, 500));
  const patch::MapCutResult east = cut({base}, segmentBox(0, 0, 500, 500));
  CHECK(west.ok && east.ok, "both halves cut");
  CHECK(west.cut == 3 && west.ends == 3 && west.nodes == 12 && west.edges == 15, "the west half: three streets cut, three ends of the map, 12 junctions, 15 roads (%d, %d, %d, %d)", west.cut, west.ends,
        west.nodes, west.edges);
  CHECK(east.cut == 3 && east.ends == 3 && east.nodes == 12 && east.edges == 15, "the east half the same (%d, %d, %d, %d)", east.cut, east.ends, east.nodes, east.edges);
  CHECK(west.tiles == 1 && east.tiles == 1 && west.files.count(tilePath(tileKey(gridIndex(-1, TILE), gridIndex(150, TILE)))) && !west.files.count(tilePath(tileKey(gridIndex(1, TILE), gridIndex(150, TILE)))),
        "each half has its own tile");
  {
    const Records w = records(west);
    int ends = 0, crossings = 0;
    for (const auto& [id, n] : w.nodes) {
      CHECK(n.x < 0, "west junction %d lies in the west (x %.2f)", id, n.x);
      if (n.t != CTRL_MAP_END) continue;
      ends++;
      CHECK(n.x > -0.06 && n.x < -0.005 && n.arms.size() == 1, "an end of the map at the seam (x %.3f, %zu arm)", n.x, n.arms.size());
      const EdgeJson& e = w.edges.at(n.arms[0].e);
      const Polyline3 pl = makePolyline(patch::netLine(e));
      CHECK(std::fabs(pl.len - 50) < 0.1, "its road is cut to the half it had in the west (%.2f m)", pl.len);
      crossings += static_cast<int>(e.x.size());
      if (!e.x.empty()) CHECK(std::fabs(e.x[0].s - 25) < 0.01, "the zebra crossing stays at 25 m (%.2f)", e.x[0].s);
    }
    CHECK(ends == 3 && crossings == 1, "three ends, the zebra crossing on its road (%d, %d)", ends, crossings);
    CHECK(w.signals.size() == 1, "the west lights (%zu)", w.signals.size());
    const Records e = records(east);
    int eCross = 0;
    for (const auto& [id, ed] : e.edges) eCross += static_cast<int>(ed.x.size());
    CHECK(eCross == 0, "no crossing in the east (%d)", eCross);
    const NetData d = netOf(west);
    int toEnd = 0;
    for (size_t k = 0; k < d.wayKind.size(); k++)
      if (d.wayKind[k] & RG_TO_MAP_END) {
        toEnd++;
        CHECK(d.first[k] == d.first[k + 1], "a way into the end of the map turns nowhere");
      }
    CHECK(toEnd == 3, "three ways lead to the end of the map (%d)", toEnd);
    CHECK(west.index.places.size() == 1 && west.index.places[0].name == "Westdorf" && west.index.spawns.size() == 1, "the west's place and start place");
    const Json bus = docOf(west, "buslines.json.gz");
    CHECK(bus.at("lines").array.size() == 1 && bus.at("lines").array[0].at("ref").asStr() == "1" && bus.at("places").asNum() == 2 && bus.at("map").asStr() == west.index.meta.generated,
          "the west's bus line (the one over the seam is left out), its stops counted anew");
    const Json signs = docOf(west, "signs.json.gz");
    CHECK(signs.at("rules").array.size() == 1, "the timed sign of the west (%zu)", signs.at("rules").array.size());
    const Json stops = docOf(east, "stops.json.gz");
    CHECK(stops.at("places").array.size() == 1 && stops.at("poles").array.size() == 1 && stops.at("poles").array[0].array[0].asNum() == 0, "the east's stop, numbered anew");
    const std::optional<FarGround> far = parseFar(plat::gunzip(west.files.at("far.bin.gz")));
    CHECK(far && far->w == 11 && std::fabs(far->base + far->heights[5] * far->step - 100) < 0.01, "the far view kept");
  }

  // ---- put together again
  patch::MapPlan both;
  both.op = "combine";
  both.inputs = {"west", "east"};
  both.name = "Grenzstadt";
  const patch::MapCutResult joined = cut({filesOf(west), filesOf(east)}, both);
  CHECK(joined.ok, "the halves combined");
  CHECK(joined.stitched == 3 && joined.ends == 0 && joined.nodes == 21 && joined.edges == 30, "three seams stitched, no end of the map left, 21 junctions, 30 roads (%d, %d, %d, %d)", joined.stitched,
        joined.ends, joined.nodes, joined.edges);
  CHECK(joined.tiles == 2 && joined.chunks == 2 && joined.tilesOf == (std::vector<int>{1, 1}), "both tiles, both chunks");
  {
    const Records j = records(joined);
    CHECK(static_cast<int>(j.nodes.size()) == joined.nodes && static_cast<int>(j.edges.size()) == joined.edges && j.nodes.rbegin()->first == joined.nodes - 1 && j.edges.rbegin()->first == joined.edges - 1,
          "the numbers dense");
    int seams = 0;
    for (const auto& [id, n] : j.nodes) {
      if (std::fabs(n.x) > 0.1) continue;
      seams++;
      CHECK(n.t == CTRL_NONE && n.arms.size() == 2, "the seam at z %.0f: a joint of two roads", n.z);
      for (const ArmJson& a : n.arms) {
        const EdgeJson& e = j.edges.at(a.e);
        const std::vector<double> p = patch::netLine(e);
        const size_t k = e.a == id ? 0 : p.size() - 3;
        CHECK((e.a == id || e.b == id) && std::hypot(p[k] - n.x, p[k + 2] - n.z) < 0.01, "a road of it ends there (%.3f, %.3f)", p[k], p[k + 2]);
      }
    }
    CHECK(seams == 3, "three seams (%d)", seams);
    CHECK(j.signals.size() == 2, "both lights (%zu)", j.signals.size());
    const Json bus = docOf(joined, "buslines.json.gz");
    CHECK(bus.at("lines").array.size() == 1 && bus.at("places").asNum() == 3, "the bus line of the west, the stops of both");
    CHECK(joined.index.places.size() == 2 && joined.index.spawns.size() == 2, "both places");
    const NetData d = netOf(joined);
    const RouteGraph g = routeGraphOfNet(d);
    const int from = wayBetween(d, -250, 200, -150, 200), to = wayBetween(d, 150, 200, 250, 200);
    const std::optional<std::vector<int>> route = from >= 0 && to >= 0 ? quickest(g, from, to) : std::nullopt;
    CHECK(route.has_value(), "the planner's network goes from the west into the east over the seam");
    int noEnd = 0;
    for (const uint8_t k : d.wayKind) noEnd += (k & RG_TO_MAP_END) ? 1 : 0;
    CHECK(noEnd == 0, "no way leads to an end of the map any more (%d)", noEnd);
  }

  // ---- the combined map as the game opens it: lanes, a car, the traffic
  {
    Opened o = open(filesOf(joined));
    World& world = o.map->world;
    CHECK(world.allEdges.size() == 30, "the game loads every road (%zu)", world.allEdges.size());
    const RouteGraph g = routeGraphOf(*o.lanes);
    // (a way from the far west to the far east on the lanes)
    int from = -1, to = -1;
    for (size_t k = 0; k < o.lanes->lanes.size(); k++) {
      const Lane* l = o.lanes->lanes[static_cast<int64_t>(k)];
      if (!l || !l->from || !l->to) continue;
      if (l->from->x < -240 && l->to->x < -140 && l->to->x > -160 && std::fabs(l->from->z - 200) < 1) from = wayOf(*l);
      if (l->from->x > 140 && l->to->x > 240 && std::fabs(l->from->z - 200) < 1) to = wayOf(*l);
    }
    CHECK(from >= 0 && to >= 0 && quickest(g, from, to).has_value(), "the lanes lead from the west into the east (%d → %d)", from, to);

    SignalSystem signals(world.signals);
    Traffic traffic(world, *o.lanes, signals);
    // the autopilot: from 40 m west of the seam on the middle street, eastwards
    Flat terrain;
    WorldGround ground(world, terrain);
    Vehicle v(COMPACT_CAR_AUTOMATIC, ground);
    v.teleport(-40, 100.02, 201.375, -PI / 2);
    v.resetDrivetrain(true);
    AutoDriverOptions opts;
    opts.spec = COMPACT_CAR_AUTOMATIC;
    opts.front = 2.2;
    traffic.targetCount = 0;
    RuleMonitor rules(world, *o.lanes, signals, traffic);
    AutoDriver driver(world, signals, rules, &traffic, opts);
    double mpos[3] = {-40, 100, 201.375};
    const std::vector<Connector*> noRoute;
    double worstOff = 0;
    for (double t = 0; t < 40 && mpos[0] < 35; t += 1.0 / 120) {
      v.getModelPosition(mpos);
      const AutoCommand& cmd = driver.step(1.0 / 120, v, mpos, noRoute);
      v.step(1.0 / 120, DriverInput{.steer = cmd.steer, .throttle = cmd.throttle, .brake = cmd.brake, .clutch = 0, .handbrake = 0, .gear = 1, .ignition = true, .starter = false});
      v.getModelPosition(mpos);
      worstOff = std::max(worstOff, std::fabs(mpos[2] - 201.375));
    }
    CHECK(mpos[0] >= 35, "the autopilot drove over the seam (x %.1f)", mpos[0]);
    CHECK(worstOff < 1.2, "in its lane all the way (at most %.2f m off)", worstOff);

    // the traffic: cars come from one half into the other
    traffic.targetCount = 24;
    traffic.spawnRadius = 600;
    const PlayerState player{.x = 0, .y = 140, .z = 450, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
    std::map<int64_t, int> sideOf;
    int over = 0;
    for (int step = 0; step < 30 * 600 && over < 6; step++) {
      signals.update(1.0 / 30);
      traffic.update(1.0 / 30, player);
      for (const TrafficCar* c : traffic.cars) {
        const int s = c->x < -5 ? -1 : c->x > 5 ? 1 : 0;
        if (s == 0) continue;
        const auto it = sideOf.find(c->id);
        if (it != sideOf.end() && it->second != s) over++;
        sideOf[c->id] = s;
      }
    }
    CHECK(over >= 6, "the traffic's cars drive from one half into the other (%d times)", over);
  }

  // ---- the plan: written and read back; a split along a line; overlapping maps
  {
    patch::MapPlan p;
    p.op = "combine";
    p.name = "Nord + Süd";
    p.inputs = {"he", "nds"};
    p.paths = {"regions/he/map.json", "regions/nds/map.json"};
    p.keep = "newer";
    p.byHand = {{"400_400", 1}};
    p.lines = {patch::PlanLine{{0, 0, 0, 500}, 0, 1}};
    patch::MapPlan back;
    std::string why;
    CHECK(patch::parsePlan(patch::planJson(p), back, &why) && back.inputs == p.inputs && back.paths == p.paths && back.keep == "newer" && back.byHand == p.byHand && back.lines.size() == 1 &&
              back.lines[0].left == 0 && back.lines[0].right == 1 && back.lines[0].p == p.lines[0].p,
          "the plan read back as written (%s)", why.c_str());
    Json bad;
    Json::parse(R"({"fsmapplan":1,"op":"combine","maps":["he"]})", bad);
    CHECK(!patch::parsePlan(bad, back, &why), "a combination of one map is no plan (%s)", why.c_str());
    // x east, z south: going south along x = 0, the east lies on the left
    CHECK(patch::sideOfLine({0, 0, 0, 500}, 100, 250) == 1 && patch::sideOfLine({0, 0, 0, 500}, -100, 250) == -1, "the sides of a line");

    patch::MapPlan split;
    split.op = "split";
    split.inputs = {""};
    split.lines = {patch::PlanLine{{0, 0, 0, 500}, 0, 0}};
    const patch::MapCutResult left = cut({base}, patch::splitSide(split, 0));
    const patch::MapCutResult right = cut({base}, patch::splitSide(split, 1));
    CHECK(left.ok && right.ok && left.tiles == 1 && right.tiles == 1 && left.cut == 3 && right.cut == 3 && left.index.places.size() == 1 && left.index.places[0].name == "Ostdorf",
          "split along x = 0: the east on the left of the line, the west on its right");

    // the whole map and its west half: they overlap in the west tile
    const std::vector<std::string> shared = patch::sharedTiles(whole.index.tiles, west.index.tiles);
    CHECK(shared.size() == 1 && shared[0] == tileKey(gridIndex(-1, TILE), gridIndex(150, TILE)), "the overlap: the west tile (%zu)", shared.size());
    patch::MapPlan over;
    over.op = "combine";
    over.inputs = {"west", "whole"};
    const patch::MapCutResult first = cut({filesOf(west), base}, over);
    CHECK(first.ok && first.tilesOf == (std::vector<int>{1, 1}) && first.stitched == 3 && first.ends == 0 && first.nodes == 21, "the first listed keeps the west tile, the other the rest; stitched (%d, %d)",
          first.stitched, first.nodes);
    over.byHand = {{tileKey(gridIndex(-1, TILE), gridIndex(150, TILE)), 1}};
    const patch::MapCutResult hand = cut({filesOf(west), base}, over);
    CHECK(hand.ok && hand.tilesOf == (std::vector<int>{0, 2}) && hand.stitched == 0 && hand.nodes == 18 && hand.edges == 27, "given by hand to the whole map: all of it from there, nothing to stitch");
    over.byHand.clear();
    over.keep = "larger";
    const patch::MapCutResult larger = cut({filesOf(west), base}, over);
    CHECK(larger.ok && larger.tilesOf == (std::vector<int>{0, 2}), "the larger map keeps the tile");
  }

  // ---- the overlap page: the regions on the world map, chosen by a tap, the plan it hands out carried out
  {
    RegionIndex idx;
    idx.latest = "whole";
    Region rw;
    rw.id = "west";
    rw.name = "Westhälfte";
    rw.box = {-500, 0, 0, 500};
    rw.map = "regions/west/map.json";
    Region rh = rw;
    rh.id = "whole";
    rh.name = "Grenzstadt";
    rh.box = {-500, 0, 500, 500};
    rh.map = "regions/whole/map.json";
    Region ra = rw;
    ra.id = "far";
    ra.name = "Anderswo";
    ra.box = {100000, 100000, 104000, 104000};
    ra.map = "regions/far/map.json";
    idx.regions = {rw, rh, ra};
    auto layer = std::make_shared<WorldLayer>();
    layer->set(WorldOutline{}, &idx, {0, 0, 0, 0}, "");
    std::map<std::string, std::shared_ptr<Mem>> filesById = {{"west", filesOf(west)}, {"whole", base}};
    std::map<std::string, MapIndexJson> indexById = {{"west", west.index}, {"whole", whole.index}};
    std::string savedName;
    Bytes saved;
    const dom::El into = dom::el("div");
    dom::body().append(into);
    std::unique_ptr<ed::MapsUi> ui;
    ed::MapsHost mh;
    mh.t = [](const std::string& key, const TrParams& params) { return ed::text(key, "en", params); };
    mh.redraw = [&] {
      into.innerHTML("");
      ui->panel(into);
    };
    mh.world = [&] { return layer; };
    mh.lang = [] { return std::string("en"); };
    mh.index = [&](const ed::PlanRegion& r) -> Task<std::optional<MapIndexJson>> {
      const auto it = indexById.find(r.id);
      return [](std::optional<MapIndexJson> i) -> Task<std::optional<MapIndexJson>> { co_return i; }(it == indexById.end() ? std::nullopt : std::optional<MapIndexJson>(it->second));
    };
    mh.save = [&](const std::string& name, const Bytes& b) {
      savedName = name;
      saved = b;
      return true;
    };
    ui = std::make_unique<ed::MapsUi>(mh);
    ui->panel(into);
    ed::MapPlanner& pl = ui->planner;
    CHECK(pl.regions.size() >= 3, "the page has the regions of the world (%zu)", pl.regions.size());
    CHECK(pl.boxOverlaps().size() == 1, "one overlap of boxes on the whole map (%zu)", pl.boxOverlaps().size());
    const auto tapWorld = [&](double x, double z) {
      const ed::MapsUi::View v = ui->view(ui->pictureWidth(), ui->pictureHeight());
      ui->tapAt(v.width / 2 + (x - v.cx) * v.scale, v.height / 2 + (z - v.cz) * v.scale);
    };
    tapWorld(-250, 250);
    CHECK(pl.chosen.size() == 1 && pl.regions[static_cast<size_t>(pl.chosen[0])].id == "west", "a tap chooses the smallest region there: the west half");
    tapWorld(250, 250);
    CHECK(pl.chosen.size() == 2 && pl.regions[static_cast<size_t>(pl.chosen[1])].id == "whole", "and then the whole map");
    CHECK(pl.regions[static_cast<size_t>(pl.chosen[0])].loaded && pl.regions[static_cast<size_t>(pl.chosen[1])].tileCount == 2, "their tiles read");
    const std::vector<ed::PlanOverlap> ov = pl.overlaps();
    CHECK(ov.size() == 1 && ov[0].exact && ov[0].tiles == 1, "they overlap in one tile");
    CHECK(into.querySelectorAll(".ed-maps-overlap").size() == 1 && into.querySelectorAll(".ed-maps-region").size() == 2, "the page says so, with both maps");
    const int westTileX = gridIndex(-1, TILE), tileZ = gridIndex(150, TILE);
    CHECK(pl.keep == "newer" && pl.ownerOf(westTileX, tileZ) == 0, "by the newer build – both of one time: the first chosen keeps it");
    into.querySelector(".ed-maps-keep-larger").click();
    CHECK(pl.keep == "larger" && pl.ownerOf(westTileX, tileZ) == 1, "the larger map keeps it");
    into.querySelector(".ed-maps-keep-first").click();
    CHECK(pl.keep == "first" && pl.ownerOf(westTileX, tileZ) == 0, "the first chosen keeps it");
    const auto runSaved = [&](int side) {
      patch::MapPlan p;
      Json j;
      std::string why;
      if (!Json::parse(std::string(saved.begin(), saved.end()), j) || !patch::parsePlan(j, p, &why)) {
        std::printf("  (the plan cannot be read: %s)\n", why.c_str());
        return patch::MapCutResult{};
      }
      std::vector<std::shared_ptr<Mem>> maps;
      for (const std::string& id : p.inputs) maps.push_back(filesById[id]);
      return cut(maps, side < 0 ? p : patch::splitSide(p, side));
    };
    into.querySelector(".ed-maps-combine").click();
    CHECK(savedName == "west-whole.combine.fsmapplan.json" && into.querySelector(".ed-maps-message"), "the plan handed out (%s), the command said", savedName.c_str());
    const patch::MapCutResult planned = runSaved(-1);
    CHECK(planned.ok && planned.stitched == 3 && planned.nodes == 21 && planned.tilesOf == (std::vector<int>{1, 1}), "the plan carried out: stitched, the west tile from the west half");
    into.querySelector(".ed-maps-hand").click();
    CHECK(pl.tool == "hand", "by hand");
    tapWorld(-250, 250);
    CHECK(pl.ownerOf(westTileX, tileZ) == 1 && pl.byHand.size() == 1, "a tap gives the west tile to the whole map");
    into.querySelector(".ed-maps-combine").click();
    const patch::MapCutResult byHand = runSaved(-1);
    CHECK(byHand.ok && byHand.tilesOf == (std::vector<int>{0, 2}) && byHand.stitched == 0, "carried out: everything from the whole map");
    // split the whole map along a line drawn over it
    into.querySelector(".ed-maps-hand").click();
    ui->planner.toggle(pl.chosen[0]);
    into.innerHTML("");
    ui->panel(into);
    CHECK(pl.chosen.size() == 1 && into.querySelector(".ed-maps-split") && !into.querySelector(".ed-maps-combine"), "one map: it can be split");
    into.innerHTML("");
    ui->panel(into);
    into.querySelector(".ed-maps-line").click();
    tapWorld(0, 0);
    tapWorld(0, 500);
    CHECK(pl.line.size() == 4, "a line of two points drawn");
    into.querySelector(".ed-maps-split").click();
    CHECK(savedName == "whole.split.fsmapplan.json", "the split's plan handed out (%s)", savedName.c_str());
    const patch::MapCutResult a = runSaved(0), b = runSaved(1);
    CHECK(a.ok && b.ok && a.cut == 3 && b.cut == 3 && a.index.places.size() == 1 && b.index.places.size() == 1 && a.index.places[0].name != b.index.places[0].name, "carried out: two maps, one of each side");
  }

  std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
  return failures ? 1 : 0;
}
