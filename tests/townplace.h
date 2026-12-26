// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The test town as the game holds a map (for road_rules_test, road_actors_test): served in a piece of the map as
 * the real one is, with the loader, the patches, the lanes, the lights, the traffic with its people, the rule
 * monitor, the route planner's network and the editor's core.
 */
#pragma once

#include <cassert>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "editor/editor.h"
#include "editor/tools/road.h"
#include "patch/apply.h"
#include "patch/attach.h"
#include "platform/native/native.h"
#include "render/tiles.h"
#include "sim/follow.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "town.h"
#include "spatial/grid.h"
#include "world/loader.h"
#include "world/routeoverlay.h"
#include "world/tilefmt.h"
#include "world/worldjson.h"

namespace fs {

inline const char* const BUILD = "2026-11-12T10:00:00.000Z";
inline const double TDT = 1.0 / 30;

class MemoryFiles : public MapFiles {
 public:
  std::map<std::string, std::string> files;
  Task<std::optional<Bytes>> bytes(std::string path) override {
    std::optional<Bytes> data;
    auto f = files.find(path);
    if (f != files.end()) data = Bytes(f->second.begin(), f->second.end());
    Resolver<std::optional<Bytes>> r;
    plat::soon([r, data = std::move(data)]() mutable { r.resolve(std::move(data)); });
    return r.task();
  }
};

/** the test town (4 × 4 junctions, 100 m apart, pavements, built-up) as a map in pieces: all of it in one chunk */
inline std::shared_ptr<MemoryFiles> townFiles(Town& town) {
  WorldChunkJson c;
  for (size_t i = 0; i < town.json.nodes.size(); i++) {
    NodeJson n = town.json.nodes[i];
    n.x += 1000;
    n.z += 1000;
    c.nodes.push_back({static_cast<int>(i), n});
  }
  for (size_t i = 0; i < town.json.edges.size(); i++) {
    EdgeJson e = town.json.edges[i];
    for (size_t k = 0; k + 2 < e.p.size(); k += 3) {
      e.p[k] += 1000;
      e.p[k + 2] += 1000;
    }
    e.f |= EF_URBAN;
    e.o = 7000 + static_cast<int64_t>(i);
    // (the streets of a row are one street by name)
    const NodeJson& a = town.json.nodes[static_cast<size_t>(e.a)];
    const NodeJson& b = town.json.nodes[static_cast<size_t>(e.b)];
    e.n = a.z == b.z ? "Row " + std::to_string(static_cast<int>(a.z / 100)) : "Column " + std::to_string(static_cast<int>(a.x / 100));
    c.edges.push_back({static_cast<int>(i), e});
  }
  const int cx = gridIndex(1100, CHUNK), cz = gridIndex(1100, CHUNK);
  assert(gridIndex(1000, CHUNK) == cx && gridIndex(1300, CHUNK) == cx);
  MapIndexJson index;
  index.version = 2;
  index.meta.name = "town";
  index.meta.generated = BUILD;
  index.tiles = GridSet::of({}).toJSON();
  index.chunks = GridSet::of({{cx, cz}}).toJSON();
  index.nodes = static_cast<int>(c.nodes.size());
  index.edges = static_cast<int>(c.edges.size());
  auto files = std::make_shared<MemoryFiles>();
  files->files["map.json"] = jsonText(index);
  files->files["w/" + std::to_string(cx) + "_" + std::to_string(cz) + ".json.gz"] = jsonText(c);
  return files;
}

/** the town as the game holds a map: loader, patches, lanes, lights, traffic with its people, rules, the planner's network */
struct Place {
  Town town;
  std::shared_ptr<MemoryFiles> files;
  std::shared_ptr<MapLoader> map;
  std::shared_ptr<patch::PatchSet> set = std::make_shared<patch::PatchSet>();
  std::unique_ptr<TileManager> tiles;
  std::unique_ptr<LaneGraph> lanes;
  std::unique_ptr<SignalSystem> signals;
  std::unique_ptr<Traffic> traffic;
  std::unique_ptr<RuleMonitor> rules;
  MapFollowers followers;
  RouteGraph graph;
  std::unique_ptr<RouteOverlay> overlay;
  std::unique_ptr<ed::Editor> ed;
  int changes = 0;

  /** `tweak`: the town's records changed before they become the map's files */
  explicit Place(const std::function<void(Town&)>& tweak = nullptr) {
    TownOptions o;
    o.pavement = 2.2;
    town = makeTown(o);
    if (tweak) tweak(town);
    files = townFiles(town);
    map = plat::native::wait(MapLoader::open(files));
    plat::native::wait(patch::attach(map, set));
    World& world = map->world;
    lanes = std::make_unique<LaneGraph>(world);
    signals = std::make_unique<SignalSystem>(world.signals);
    traffic = std::make_unique<Traffic>(world, *lanes, *signals);
    rules = std::make_unique<RuleMonitor>(world, *lanes, *signals, *traffic);
    followers.lanes = lanes.get();
    followers.traffic = traffic.get();
    followers.signals = signals.get();
    followers.rules = rules.get();
    followMap(*map, followers);
    // (as the game: after the lanes, the roads a patch changed go into the planner's network)
    map->listen(MapListener{[this](const WorldChange& c) {
                              if (!overlay) return;
                              for (const Edge* e : c.edges)
                                if (overlay->has(e->id) || set->netTouched.count(e->id)) overlay->follow(*lanes, *e);
                              overlay->flush();
                            },
                            [](const WorldChange&) {}});
    plat::native::wait(map->loadAll());
    graph = routeGraphOf(*lanes);
    overlay = std::make_unique<RouteOverlay>(graph);
    TileGrid grid;
    grid.x0 = -GRID_OFFSET;
    grid.z0 = -GRID_OFFSET;
    grid.size = TILE;
    grid.has = [](int, int) { return false; };
    tiles = std::make_unique<TileManager>(grid, "http://test/map/");
    ed::EditorHost h;
    h.tiles = tiles.get();
    h.map = map;
    h.patches = set;
    h.game = "2.2.0-test";
    h.netChanged = [this] { changes++; };
    ed = std::make_unique<ed::Editor>(std::move(h));
  }

  World& world() { return map->world; }
  const Edge& edge(int id) { return *map->world.edges[id]; }
  /** the street between two grid points */
  int street(int i0, int j0, int i1, int j1) { return town.street(i0, j0, i1, j1); }
  void select(int id) {
    const Edge& e = edge(id);
    PolySample s;
    samplePolyline(e.pl, e.len / 2, s);
    ed->others.clear();
    ed->select(ed::edgeThing(e, s.x, s.y, s.z));
  }
  void settle() { plat::native::wait(ed->settled()); }
  bool change(const std::string& key, const Json& v) {
    const bool ok = ed->set(key, v);
    settle();
    return ok;
  }
  /** the way of a street that leaves the grid point (i, j) */
  int wayFrom(int id, int i, int j) { return id * 2 + (edge(id).a->id == town.node(i, j) ? 0 : 1); }
  Lane* laneFrom(int id, int i, int j) {
    const LaneGraph::EdgeLanes* el = lanes->edgeLanes[id];
    const std::vector<Lane*>& list = edge(id).a->id == town.node(i, j) ? el->fwd : el->back;
    return list.empty() ? nullptr : list[0];
  }
};

}  // namespace fs
