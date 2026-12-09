// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The test town (tests/town.h) as a map in pieces, for the editor's tests of lane C: a grid of 3 × 3 junctions
 * 100 m apart with traffic lights at the middle one – a T: the street to the north is left out –, everything in
 * one chunk, served from memory to a real loader with the patches' set hooked in, the lanes following the roads
 * and the lights running.
 */
#pragma once

#include <memory>
#include <string>

#include "editor_place.h"
#include "sim/signals.h"
#include "town.h"

namespace fs::edtest {

inline const char* const BUILT = "2026-11-20T08:00:00.000Z";

/** the test town with lights at its middle junction, as a map in pieces: everything in one chunk */
struct TownMap {
  Town town;
  std::shared_ptr<MemoryFiles> files = std::make_shared<MemoryFiles>();
  std::shared_ptr<MapLoader> map;
  std::shared_ptr<patch::PatchSet> set = std::make_shared<patch::PatchSet>();
  std::unique_ptr<LaneGraph> lanes;
  std::unique_ptr<SignalSystem> signals;
  std::string chunkKey;
  int lights = 0;

  /** (2.5.0, lane z: `block` – the junctions further apart, for roads long enough for a 2+1 road) */
  explicit TownMap(const patch::PatchStore* store = nullptr, double block = 100) {
    TownOptions o;
    o.block = block;
    o.cols = 3;
    o.rows = 3;
    o.lights = {{1, 1}};
    // (a T at the middle: the street to the north is left out – the main road may get a green arrow)
    o.missing = {{1, 0, 1, 1}};
    town = makeTown(o);
    WorldChunkJson c;
    for (size_t i = 0; i < town.json.nodes.size(); i++) c.nodes.emplace_back(static_cast<int>(i), town.json.nodes[i]);
    for (size_t i = 0; i < town.json.edges.size(); i++) c.edges.emplace_back(static_cast<int>(i), town.json.edges[i]);
    for (size_t i = 0; i < town.json.signals.size(); i++) c.signals.emplace_back(static_cast<int>(i), town.json.signals[i]);
    const int cx = gridIndex(100, CHUNK), cz = gridIndex(100, CHUNK);
    chunkKey = tileKey(cx, cz);
    MapIndexJson index;
    index.version = 2;
    index.meta = town.json.meta;
    index.meta.generated = BUILT;
    index.tiles = GridSet::of({}).toJSON();
    index.chunks = GridSet::of({{cx, cz}}).toJSON();
    index.nodes = static_cast<int>(c.nodes.size());
    index.edges = static_cast<int>(c.edges.size());
    files->files["map.json"] = jsonText(index);
    files->files["w/" + chunkKey + ".json.gz"] = jsonText(c);
    map = plat::native::wait(MapLoader::open(files));
    if (store) store->addTo(*set, "");
    plat::native::wait(patch::attach(map, set));
    lanes = std::make_unique<LaneGraph>(map->world);
    LaneGraph* l = lanes.get();
    map->listen(MapListener{[l](const WorldChange& ch) {
                              for (Edge* e : ch.edges) l->addEdge(*e);
                              for (Node* n : ch.nodes) l->completeNode(*n);
                            },
                            [l](const WorldChange& ch) {
                              for (Node* n : ch.nodes) l->removeNode(*n);
                              for (Edge* e : ch.edges) l->removeEdge(*e);
                            }});
    plat::native::wait(map->loadAll());
    signals = std::make_unique<SignalSystem>(map->world.signals);
  }
  EditorHost host(patch::PatchStore* store) {
    EditorHost h;
    h.map = map;
    h.patches = set;
    h.store = store;
    h.game = "2.2.0-test";
    h.signalChanged = [this](int id) { signals->reread(id); };
    return h;
  }
  const SignalControllerJson& record() { return *map->world.signals[lights]; }
};

}  // namespace fs::edtest
