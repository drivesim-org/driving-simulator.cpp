// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The network's structure changed by patches and in the editor (slice R2 of docs/EDITOR.md; patch/netops.h,
 * editor/tools/roadnet_edit.cpp):
 *
 *  - the applier on a town that lies in two chunks of the network: a road taken away, given another centre line,
 *    cut in two, two roads joined, two junctions made one, a new road – each chunk gets the same records of what
 *    both hold, the junctions are whole again (their arms in order, their cuts, who gives way), and the world
 *    loaded from the patched chunks holds exactly that; what would need another chunk's records is refused;
 *  - the editor on the test town: a road deleted, reshaped, cut, joined, junctions welded – the world, the lanes
 *    and the picture (RoadRegen) follow at once, and undo brings everything back.
 *
 * (No "LINK" line: the editor needs every layer.)
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "patch/apply.h"
#include "patch/attach.h"
#include "patch/format.h"
#include "patch/netops.h"
#include "town.h"
#include "townplace.h"
#include "spatial/grid.h"
#include "world/worldjson.h"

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

const char* const BUILT2 = "2026-12-01T10:00:00.000Z";

std::shared_ptr<patch::PatchDoc> doc(const std::string& opsJson, const char* id = "p-struct001") {
  auto d = std::make_shared<patch::PatchDoc>();
  std::string why;
  const std::string text = std::string("{\"fspatch\":1,\"id\":\"") + id + "\",\"title\":\"t\",\"base\":[{\"region\":\"\",\"generated\":\"" + BUILT2 + "\"}],\"ops\":[" + opsJson + "]}";
  const bool ok = patch::parsePatch(text, *d, &why);
  if (!ok) std::printf("patch not read: %s\n", why.c_str());
  assert(ok);
  return d;
}

/**
 * The test town (4 × 3 junctions, 100 m apart) laid across the edge between two chunks of the network (x = 0):
 * columns at x −150, −50 (chunk "49_50") and 50, 150 (chunk "50_50") – a map in pieces, read by a real loader.
 */
struct TwoChunks {
  Town town;
  std::map<std::string, WorldChunkJson> chunks;
  std::shared_ptr<MemoryFiles> files = std::make_shared<MemoryFiles>();
  int edges = 0, nodes = 0;

  TwoChunks() {
    TownOptions o;
    o.cols = 4;
    o.rows = 3;
    o.pavement = 2;
    town = makeTown(o);
    for (size_t i = 0; i < town.json.nodes.size(); i++) {
      NodeJson n = town.json.nodes[i];
      n.x -= 150;
      n.z += 1000;
      chunks[patch::netChunkOf(n.x, n.z)].nodes.emplace_back(static_cast<int>(i), n);
    }
    for (size_t i = 0; i < town.json.edges.size(); i++) {
      EdgeJson e = town.json.edges[i];
      for (size_t k = 0; k + 2 < e.p.size(); k += 3) {
        e.p[k] -= 150;
        e.p[k + 2] += 1000;
      }
      e.f |= EF_URBAN;
      std::set<std::string> in;
      for (int end : {e.a, e.b}) {
        const NodeJson& n = town.json.nodes[static_cast<size_t>(end)];
        in.insert(patch::netChunkOf(n.x - 150, n.z + 1000));
      }
      for (const std::string& k : in) chunks[k].edges.emplace_back(static_cast<int>(i), e);
    }
    edges = static_cast<int>(town.json.edges.size());
    nodes = static_cast<int>(town.json.nodes.size());
  }
  /** a street between grid points */
  int street(int i0, int j0, int i1, int j1) const { return town.street(i0, j0, i1, j1); }
  int node(int i, int j) const { return town.node(i, j); }

  /** every chunk patched by the patches given (in order) */
  std::map<std::string, WorldChunkJson> patched(patch::PatchSet& set) const {
    std::map<std::string, WorldChunkJson> out = chunks;
    for (auto& [key, c] : out) set.applyNet(c, key);
    return out;
  }
  patch::PatchSet setOf(const std::vector<std::shared_ptr<patch::PatchDoc>>& docs) const {
    patch::PatchSet set;
    set.generated = BUILT2;
    set.firstEdge = edges;
    set.firstNode = nodes;
    for (const auto& d : docs) set.add(d);
    return set;
  }
  /** the map, loaded whole with these patches */
  std::shared_ptr<MapLoader> load(const std::vector<std::shared_ptr<patch::PatchDoc>>& docs, std::shared_ptr<patch::PatchSet>& set) {
    MapIndexJson index;
    index.version = 2;
    index.meta.name = "two chunks";
    index.meta.generated = BUILT2;
    index.tiles = GridSet::of({}).toJSON();
    std::vector<std::pair<int, int>> cs;
    for (const auto& [key, c] : chunks) {
      const size_t bar = key.find('_');
      cs.push_back({std::atoi(key.substr(0, bar).c_str()), std::atoi(key.substr(bar + 1).c_str())});
      files->files["w/" + key + ".json.gz"] = jsonText(c);
    }
    index.chunks = GridSet::of(cs).toJSON();
    index.nodes = nodes;
    index.edges = edges;
    files->files["map.json"] = jsonText(index);
    std::shared_ptr<MapLoader> map = plat::native::wait(MapLoader::open(files));
    set = std::make_shared<patch::PatchSet>();
    for (const auto& d : docs) set->add(d, true);
    plat::native::wait(patch::attach(map, set));
    plat::native::wait(map->loadAll());
    return map;
  }
};

const EdgeJson* edgeIn(const WorldChunkJson& c, int id) {
  for (const auto& [i, e] : c.edges)
    if (i == id) return &e;
  return nullptr;
}
const NodeJson* nodeIn(const WorldChunkJson& c, int id) {
  for (const auto& [i, n] : c.nodes)
    if (i == id) return &n;
  return nullptr;
}
/** a road's record as both chunks have to agree on it – without its cuts: a chunk works out the cut only at its own
 *  junctions (patch/netops.h: the seam of centimetres where a changed junction's road reaches into another chunk) */
std::string edgeText(const EdgeJson& e) {
  EdgeJson c = e;
  c.ca = c.cb = 0;
  return jsonText(c);
}

/** both chunks hold the same record of a road that is in both (none: the same) */
bool agree(const std::map<std::string, WorldChunkJson>& cs, int id) {
  const EdgeJson* first = nullptr;
  for (const auto& [key, c] : cs) {
    const EdgeJson* e = edgeIn(c, id);
    if (!e) continue;
    if (!first) first = e;
    else if (edgeText(*first) != edgeText(*e)) {
      std::printf("  road %d:\n  %s\n  %s\n", id, edgeText(*first).c_str(), edgeText(*e).c_str());
      return false;
    }
  }
  return true;
}
int armsOf(const NodeJson* n) { return n ? static_cast<int>(n->arms.size()) : -1; }

/** the junctions' records name only roads of their chunk that end there; every road of a chunk has a junction in it */
bool consistent(const std::map<std::string, WorldChunkJson>& cs, std::string& why) {
  for (const auto& [key, c] : cs) {
    for (const auto& [id, n] : c.nodes) {
      if (patch::netChunkOf(n.x, n.z) != key) {
        why = "junction " + std::to_string(id) + " is not of " + key;
        return false;
      }
      for (const ArmJson& a : n.arms) {
        const EdgeJson* e = edgeIn(c, a.e);
        if (!e || (e->a != id && e->b != id)) {
          why = "junction " + std::to_string(id) + " names road " + std::to_string(a.e);
          return false;
        }
      }
    }
    for (const auto& [id, e] : c.edges)
      if (!nodeIn(c, e.a) && !nodeIn(c, e.b)) {
        why = "road " + std::to_string(id) + " has no junction in " + key;
        return false;
      }
  }
  return true;
}

// --- the applier ---------------------------------------------------------------------------------------------

void applierTakesAway() {
  TwoChunks t;
  const int across = t.street(1, 1, 2, 1);  // from x −50 to x 50: in both chunks
  const std::string ops = "{\"op\":\"del\",\"t\":{\"k\":\"edge\",\"n\":" + std::to_string(across) + "}}";
  patch::PatchSet set = t.setOf({doc(ops)});
  const auto cs = t.patched(set);
  std::string why;
  CHECK(consistent(cs, why), "after a road went: %s", why.c_str());
  CHECK(!edgeIn(cs.at("49_50"), across) && !edgeIn(cs.at("50_50"), across), "the road is gone from both chunks");
  CHECK(armsOf(nodeIn(cs.at("49_50"), t.node(1, 1))) == 3 && armsOf(nodeIn(cs.at("50_50"), t.node(2, 1))) == 3, "its junctions have three arms each");
  CHECK(set.count(patch::OpState::Applied) == 1, "applied: %s", set.reportText().c_str());
  CHECK(set.netGone.count(across) && set.netBase.count(across), "the road gone is known with its record");
  // (who gives way at a junction of three equal streets in a town: right before left, as the map's build has it)
  const NodeJson* j = nodeIn(cs.at("49_50"), t.node(1, 1));
  CHECK(j && j->t == CTRL_RBL && j->fr.size() == 3, "a T of streets: right before left, three corners (%d, %zu)", j ? j->t : -1, j ? j->fr.size() : 0);
  // a corner of the town (two roads) loses one: a dead end
  const int corner = t.street(0, 0, 1, 0);
  patch::PatchSet set2 = t.setOf({doc("{\"op\":\"del\",\"t\":{\"k\":\"edge\",\"n\":" + std::to_string(corner) + "}}")});
  const auto cs2 = t.patched(set2);
  CHECK(armsOf(nodeIn(cs2.at("49_50"), t.node(0, 0))) == 1 && nodeIn(cs2.at("49_50"), t.node(0, 0))->t == CTRL_NONE, "a corner that lost a road is the end of the other");
  // the world loaded from the patched chunks
  std::shared_ptr<patch::PatchSet> live;
  TwoChunks t3;
  std::shared_ptr<MapLoader> map = t3.load({doc(ops)}, live);
  const World& w = map->world;
  CHECK(!w.edges[across], "the world has no such road");
  CHECK(w.nodes[t3.node(1, 1)] && !w.nodes[t3.node(1, 1)]->stub && w.nodes[t3.node(1, 1)]->arms.size() == 3 && w.nodes[t3.node(1, 1)]->shape, "its junction is whole, with three arms");
  CHECK(static_cast<int>(w.allEdges.size()) == t3.edges - 1, "every other road is there (%zu)", w.allEdges.size());
}

void applierCuts() {
  TwoChunks t;
  const int across = t.street(1, 1, 2, 1);
  // cut 30 m from x −50: at x −20 – in the first chunk
  const std::string ops = "{\"op\":\"split\",\"id\":\"7\",\"t\":{\"k\":\"edge\",\"n\":" + std::to_string(across) + "},\"v\":{\"s\":30}}";
  patch::PatchSet set = t.setOf({doc(ops)});
  const auto cs = t.patched(set);
  std::string why;
  CHECK(consistent(cs, why), "after a cut: %s", why.c_str());
  const int nn = set.madeNet("node", "p-struct001:7"), ne = set.madeNet("edge", "p-struct001:7");
  CHECK(nn == t.nodes && ne == t.edges, "the new junction and road get the numbers after the map's (%d, %d)", nn, ne);
  const EdgeJson* first = edgeIn(cs.at("49_50"), across);
  const NodeJson* mid = nodeIn(cs.at("49_50"), nn);
  CHECK(first && first->b == nn && !edgeIn(cs.at("50_50"), across), "the first part ends at the new junction, in the first chunk only");
  CHECK(mid && mid->arms.size() == 2 && std::abs(mid->x - (-20)) < 0.02 && !nodeIn(cs.at("50_50"), nn), "the new junction is at x −20 (%.2f), in its chunk", mid ? mid->x : 0);
  CHECK(edgeIn(cs.at("49_50"), ne) && edgeIn(cs.at("50_50"), ne) && agree(cs, ne), "the second part is in both chunks, the same");
  const NodeJson* far = nodeIn(cs.at("50_50"), t.node(2, 1));
  bool renamed = false;
  for (const ArmJson& a : far->arms) renamed = renamed || a.e == ne;
  CHECK(renamed, "the junction at the far end names the second part");
  const EdgeJson* second = edgeIn(cs.at("50_50"), ne);
  CHECK(second && std::abs(patch::netLine(*second)[0] - (-20)) < 0.02 && second->a == nn && second->b == t.node(2, 1), "the second part runs from the cut on");
  // the world
  std::shared_ptr<patch::PatchSet> live;
  TwoChunks t2;
  std::shared_ptr<MapLoader> map = t2.load({doc(ops)}, live);
  const World& w = map->world;
  CHECK(w.edges[across] && w.edges[ne] && w.nodes[nn] && !w.nodes[nn]->stub, "the world has both parts and the junction between them");
  if (w.edges[across] && w.edges[ne]) CHECK(std::abs(w.edges[across]->len - 30) < 0.5 && std::abs(w.edges[ne]->len - 70) < 0.5, "30 m and 70 m (%.1f, %.1f)", w.edges[across]->len, w.edges[ne]->len);
  // cut where neither end's chunk is: refused in both chunks alike – here a cut of a road of one chunk is never refused
  // (and two cuts of one road, one after the other: the second cuts the first part)
  const std::string two = ops + ",{\"op\":\"split\",\"id\":\"8\",\"t\":{\"k\":\"edge\",\"n\":" + std::to_string(across) + "},\"v\":{\"s\":10}}";
  patch::PatchSet set3 = t.setOf({doc(two)});
  const auto cs3 = t.patched(set3);
  CHECK(consistent(cs3, why), "two cuts: %s", why.c_str());
  CHECK(set3.count(patch::OpState::Applied) == 2, "both applied: %s", set3.reportText().c_str());
}

void applierJoinsAndWelds() {
  TwoChunks t;
  // the corner (0, 0) has two roads: one now
  const int a = t.street(0, 0, 1, 0), b = t.street(0, 0, 0, 1);
  std::string ops = "{\"op\":\"join\",\"t\":{\"k\":\"node\",\"n\":" + std::to_string(t.node(0, 0)) + "}}";
  patch::PatchSet set = t.setOf({doc(ops)});
  auto cs = t.patched(set);
  std::string why;
  CHECK(consistent(cs, why), "after a join: %s", why.c_str());
  const int keep = std::min(a, b), drop = std::max(a, b);
  CHECK(edgeIn(cs.at("49_50"), keep) && !edgeIn(cs.at("49_50"), drop) && !nodeIn(cs.at("49_50"), t.node(0, 0)), "one road, the junction gone");
  if (const EdgeJson* e = edgeIn(cs.at("49_50"), keep)) CHECK(std::abs(makePolyline(patch::netLine(*e)).len - 200) < 0.5, "200 m long");
  // a corner across the chunks' edge cannot be joined: (1, 0) and (2, 0) are on both sides – the junction (2, 0)
  // has three roads anyway; the corner (3, 0) joins roads of the second chunk
  ops = "{\"op\":\"join\",\"t\":{\"k\":\"node\",\"n\":" + std::to_string(t.node(3, 0)) + "}}";
  patch::PatchSet set2 = t.setOf({doc(ops)});
  cs = t.patched(set2);
  CHECK(consistent(cs, why) && set2.count(patch::OpState::Applied) == 1, "the other corner joins too: %s %s", why.c_str(), set2.reportText().c_str());
  // weld (1, 1) into (1, 2): the road between them goes, the roads at (1, 1) end at (1, 2)
  const int between = t.street(1, 1, 1, 2), side = t.street(0, 1, 1, 1);
  ops = "{\"op\":\"weld\",\"t\":{\"k\":\"node\",\"n\":" + std::to_string(t.node(1, 1)) + "},\"v\":{\"into\":{\"k\":\"node\",\"n\":" + std::to_string(t.node(1, 2)) + ",\"at\":[-50,1200]}}}";
  patch::PatchSet set3 = t.setOf({doc(ops)});
  cs = t.patched(set3);
  CHECK(consistent(cs, why), "after a weld: %s", why.c_str());
  CHECK(!edgeIn(cs.at("49_50"), between) && !nodeIn(cs.at("49_50"), t.node(1, 1)), "the road between them and the junction welded away are gone");
  const NodeJson* k = nodeIn(cs.at("49_50"), t.node(1, 2));
  CHECK(armsOf(k) == 5, "the junction kept has its own three roads and the other's two besides (%d)", armsOf(k));
  const EdgeJson* moved = edgeIn(cs.at("49_50"), side);
  CHECK(moved && (moved->a == t.node(1, 2) || moved->b == t.node(1, 2)), "a side road ends at the junction kept");
  const EdgeJson* acrossNow = edgeIn(cs.at("50_50"), t.street(1, 1, 2, 1));
  CHECK(acrossNow && (acrossNow->a == t.node(1, 2) || acrossNow->b == t.node(1, 2)), "the road into the other chunk ends there in the other chunk (%d %d)", acrossNow ? acrossNow->a : -1, acrossNow ? acrossNow->b : -1);
  CHECK(agree(cs, t.street(1, 1, 2, 1)), "both chunks have the same record of it");
  // welded across the chunks' edge: refused
  ops = "{\"op\":\"weld\",\"t\":{\"k\":\"node\",\"n\":" + std::to_string(t.node(1, 1)) + "},\"v\":{\"into\":{\"k\":\"node\",\"n\":" + std::to_string(t.node(2, 1)) + ",\"at\":[50,1100]}}}";
  patch::PatchSet set4 = t.setOf({doc(ops)});
  cs = t.patched(set4);
  CHECK(set4.count(patch::OpState::Unsupported) == 1 && set4.count(patch::OpState::Applied) == 0, "junctions in two chunks are not made one: %s", set4.reportText().c_str());
  CHECK(edgeIn(cs.at("49_50"), t.street(1, 1, 2, 1)) && consistent(cs, why), "and nothing changed");
  // the world with the weld
  std::shared_ptr<patch::PatchSet> live;
  TwoChunks t5;
  const std::string weld = "{\"op\":\"weld\",\"t\":{\"k\":\"node\",\"n\":" + std::to_string(t5.node(1, 1)) + "},\"v\":{\"into\":{\"k\":\"node\",\"n\":" + std::to_string(t5.node(1, 2)) + ",\"at\":[-50,1200]}}}";
  std::shared_ptr<MapLoader> map = t5.load({doc(weld)}, live);
  CHECK(!map->world.nodes[t5.node(1, 1)] && map->world.nodes[t5.node(1, 2)] && map->world.nodes[t5.node(1, 2)]->arms.size() == 5, "the world: one junction of five roads");
}

void applierShapesAndAdds() {
  TwoChunks t;
  const int across = t.street(1, 1, 2, 1);
  // a bend in the middle; the ends stay at the junctions whatever the line says
  std::string ops = "{\"op\":\"geom\",\"t\":{\"k\":\"edge\",\"n\":" + std::to_string(across) + "},\"p\":[-49,0,1101,0,0,1110,49,0,1101]}";
  patch::PatchSet set = t.setOf({doc(ops)});
  auto cs = t.patched(set);
  std::string why;
  CHECK(consistent(cs, why) && agree(cs, across), "after a new line: %s", why.c_str());
  const std::vector<double> line = patch::netLine(*edgeIn(cs.at("49_50"), across));
  CHECK(line.size() == 9 && std::abs(line[0] + 50) < 0.01 && std::abs(line[2] - 1100) < 0.01 && std::abs(line[5] - 1110) < 0.01 && std::abs(line[6] - 50) < 0.01, "bent, its ends at the junctions");
  // a new road from (1, 0) to (2, 2) – across the chunks – and one with an end of its own
  ops = "{\"op\":\"add\",\"k\":\"edge\",\"id\":\"9\",\"v\":{\"c\":11,\"lf\":1,\"lb\":1,\"lw\":3,\"w\":6,\"mf\":30,\"mb\":30,\"n\":\"Neuer Weg\",\"p\":[-50,100,1000,0,100,1100,50,100,1200],"
        "\"a\":{\"k\":\"node\",\"n\":" + std::to_string(t.node(1, 0)) + "},\"b\":{\"k\":\"node\",\"n\":" + std::to_string(t.node(2, 2)) + "}}},"
        "{\"op\":\"add\",\"k\":\"edge\",\"id\":\"10\",\"v\":{\"c\":11,\"lf\":1,\"lb\":1,\"lw\":3,\"w\":6,\"p\":[150,0,1200,250,0,1200],\"a\":{\"k\":\"node\",\"n\":" + std::to_string(t.node(3, 2)) + "}}}";
  patch::PatchSet set2 = t.setOf({doc(ops)});
  cs = t.patched(set2);
  CHECK(consistent(cs, why), "after new roads: %s", why.c_str());
  const int road = set2.madeNet("edge", "p-struct001:9"), stub = set2.madeNet("edge", "p-struct001:10"), end = set2.madeNet("node", "p-struct001:10.b");
  CHECK(road == t.edges && stub == t.edges + 1 && end == t.nodes, "numbered after the map's (%d %d %d)", road, stub, end);
  CHECK(edgeIn(cs.at("49_50"), road) && edgeIn(cs.at("50_50"), road) && agree(cs, road), "the road across is in both chunks");
  CHECK(armsOf(nodeIn(cs.at("49_50"), t.node(1, 0))) == 4 && armsOf(nodeIn(cs.at("50_50"), t.node(2, 2))) == 4, "its junctions have an arm more");
  const NodeJson* deadEnd = nodeIn(cs.at("50_50"), end);
  CHECK(deadEnd && deadEnd->arms.size() == 1 && std::abs(deadEnd->x - 250) < 0.01, "a new end of the road where it was drawn");
  CHECK(set2.netTouched.count(road) && set2.netTouched.count(stub), "the new roads are known as changed");
  std::shared_ptr<patch::PatchSet> live;
  TwoChunks t2;
  std::shared_ptr<MapLoader> map = t2.load({doc(ops)}, live);
  const World& w = map->world;
  CHECK(w.edges[road] && w.edges[stub] && w.nodes[end] && !w.nodes[end]->stub, "the world has the new roads and the new end");
  if (const Node* n = w.nodes[t2.node(1, 0)]) CHECK(n->arms.size() == 4 && n->shape, "a junction of four roads now");
  // compaction keeps a change after a cut to the first part
  std::vector<patch::Op> list = doc("{\"op\":\"set\",\"t\":{\"k\":\"edge\",\"n\":3},\"v\":{\"mf\":30}},{\"op\":\"split\",\"id\":\"1\",\"t\":{\"k\":\"edge\",\"n\":3},\"v\":{\"s\":20}},"
                                    "{\"op\":\"set\",\"t\":{\"k\":\"edge\",\"n\":3},\"v\":{\"mf\":20}}")
                                    ->ops;
  patch::compact(list);
  CHECK(list.size() == 3, "a change after a cut is not folded into the one before (%zu)", list.size());
}

// --- the editor ------------------------------------------------------------------------------------------------

/** how many arms the world's junction has (-1: none such) */
int arms(Place& p, int node) {
  const Node* n = p.world().nodes[node];
  return n && !n->stub ? static_cast<int>(n->arms.size()) : -1;
}

void editorDeletes() {
  Place p;
  const int mid = p.street(1, 1, 2, 1);
  const int a = p.town.node(1, 1), b = p.town.node(2, 1);
  const PolySample s = [&] {
    PolySample out;
    samplePolyline(p.edge(mid).pl, p.edge(mid).len / 2, out);
    return out;
  }();
  p.select(mid);
  CHECK(arms(p, a) == 4 && arms(p, b) == 4, "two junctions of four roads");
  CHECK(p.ed->deleteRoads(), "the road is deleted");
  p.settle();
  CHECK(!p.world().edges[mid], "the world has it no more");
  CHECK(arms(p, a) == 3 && arms(p, b) == 3 && p.world().nodes[a]->shape, "its junctions are whole, with three roads");
  CHECK(!p.lanes->edgeLanes[mid], "it has no lanes");
  CHECK(!p.ed->selected, "nothing is selected");
  ed::RoadRegen* rr = p.ed->roadRegen();
  CHECK(rr && rr->masked(s.x, s.z), "where it was the tiles' picture is masked");
  CHECK(rr && rr->made() && rr->junctions() >= 2, "its junctions are made anew (%zu)", rr ? rr->junctions() : 0);
  const patch::Loaded* l = p.set->byId(p.ed->session.id);
  CHECK(l && l->doc->ops.size() == 1 && l->doc->ops[0].op == "del" && l->doc->ops[0].t.osm.size() == 3, "the patch says so, the road named by its way too");
  // a way of the traffic does not lead over it (the lanes' own planner): from the west of the row to its east
  {
    const std::vector<Connector*> way = p.lanes->route(*p.laneFrom(p.street(0, 1, 1, 1), 0, 1), p.edge(p.street(2, 1, 3, 1)));
    bool over = false;
    for (const Connector* c : way) over = over || (c->to && c->to->edge && c->to->edge->id == mid);
    CHECK(!way.empty() && !over, "a way round it is found (%zu steps)", way.size());
  }
  CHECK(p.ed->undo(), "undone");
  p.settle();
  CHECK(p.world().edges[mid] && arms(p, a) == 4 && arms(p, b) == 4 && p.lanes->edgeLanes[mid], "the road is back, its junctions have four roads again");
  CHECK(p.ed->redo(), "done again");
  p.settle();
  CHECK(!p.world().edges[mid], "and gone again");
  // several at once
  while (p.ed->undo()) p.settle();
  p.select(p.street(0, 2, 1, 2));
  p.ed->others.push_back(ed::edgeThing(p.edge(p.street(1, 2, 2, 2)), 0, 0, 0));
  CHECK(p.ed->deleteRoads(), "two roads deleted in one step");
  p.settle();
  CHECK(!p.world().edges[p.street(0, 2, 1, 2)] && !p.world().edges[p.street(1, 2, 2, 2)] && p.ed->session.cursor == 1, "both gone, one step");
}

void editorReshapes() {
  Place p;
  const int mid = p.street(1, 1, 2, 1);
  p.select(mid);
  const std::vector<double> was = p.edge(mid).pl.pts;
  const double ax = was[0], az = was[2], bx = was[was.size() - 3], bz = was[was.size() - 1];
  const double mx = (ax + bx) / 2, mz = (az + bz) / 2;
  // bent 8 m to one side in the middle (the ends: anywhere – they stay)
  CHECK(p.ed->reshapeRoad({ax + 3, 0, az + 3, mx, 0, mz + 8, bx, 0, bz}), "reshaped");
  p.settle();
  const Edge* e = p.world().edges[mid];
  CHECK(e && e->pl.pts.size() == 9 && std::abs(e->pl.pts[5] - (mz + 8)) < 0.01 && std::abs(e->pl.pts[0] - ax) < 0.01 && std::abs(e->pl.pts[2] - az) < 0.01, "the world's road is bent, its ends at its junctions");
  CHECK(p.ed->selected && p.ed->selected->ref.n == mid, "it stays selected");
  ed::RoadRegen* rr = p.ed->roadRegen();
  CHECK(rr && rr->masked(mx, mz) && rr->masked(mx, mz + 8), "the place where it was and where it is are made anew");
  CHECK(p.ed->undo(), "undone");
  p.settle();
  CHECK(p.world().edges[mid] && p.world().edges[mid]->pl.pts == was, "straight again");
}

void editorCutsJoinsWelds() {
  Place p;
  const int mid = p.street(1, 1, 2, 1);
  p.select(mid);
  const Edge& e = p.edge(mid);
  PolySample s;
  samplePolyline(e.pl, 40, s);
  const int nodesBefore = static_cast<int>(p.world().allNodes.size());
  CHECK(p.ed->splitRoad(s.x, s.z), "cut 40 m along");
  p.settle();
  const int newNode = p.set->firstNode, newEdge = p.set->firstEdge;
  CHECK(p.world().edges[newEdge] && p.world().nodes[newNode] && arms(p, newNode) == 2, "a junction of two roads where it was cut");
  CHECK(p.world().edges[mid] && std::abs(p.world().edges[mid]->len - 40) < 0.5, "the road selected is the first part, 40 m (%.1f)", p.world().edges[mid] ? p.world().edges[mid]->len : 0);
  CHECK(static_cast<int>(p.world().allNodes.size()) == nodesBefore + 1, "one junction more");
  CHECK(p.lanes->edgeLanes[newEdge] && p.lanes->edgeLanes[mid], "both parts have lanes");
  // the second part is changed by itself
  p.select(newEdge);
  CHECK(p.change("mf", Json(20)), "a limit on the second part");
  CHECK(p.world().edges[newEdge] && p.lanes->edgeLanes[newEdge]->fwd[0]->limit < 6, "it has it (%.1f m/s)", p.lanes->edgeLanes[newEdge]->fwd[0]->limit);
  CHECK(p.world().edges[mid] && p.lanes->edgeLanes[mid]->fwd[0]->limit > 10, "the first part has not");
  // joined again
  CHECK(p.ed->joinAt(newNode), "joined at the new junction");
  p.settle();
  CHECK(!p.world().nodes[newNode] && !p.world().edges[newEdge] && p.world().edges[mid] && std::abs(p.world().edges[mid]->len - 100) < 0.5, "one road of 100 m again");
  while (p.ed->undo()) p.settle();
  CHECK(!p.world().edges[newEdge] && !p.world().nodes[newNode] && std::abs(p.world().edges[mid]->len - 100) < 0.5, "all undone: as the map has it");
  // a junction made one with its neighbour
  const int from = p.town.node(1, 1), into = p.town.node(1, 2);
  CHECK(p.ed->weldCandidate(from, 120) >= 0, "a junction to weld with is found within 120 m");
  CHECK(p.ed->weldNodes(from, into), "welded");
  p.settle();
  CHECK(!p.world().nodes[from] && arms(p, into) == 6, "one junction of six roads (%d)", arms(p, into));
  CHECK(!p.world().edges[p.street(1, 1, 1, 2)], "the road between them is gone");
  CHECK(p.ed->undo(), "undone");
  p.settle();
  CHECK(arms(p, from) == 4 && arms(p, into) == 4 && p.world().edges[p.street(1, 1, 1, 2)], "two junctions of four again");
}

/**
 * A dual road: the town's first street of the top row made the southern carriageway (one way east, no pavement on
 * its median side), a carriageway 12 m to the north (one way west) beside it, between junctions of its own – the one
 * in the west continues to the west, the one in the east has a side road to the north.
 */
void dualRoad(Town& t) {
  WorldJson& j = t.json;
  const int e1 = t.street(0, 0, 1, 0);
  EdgeJson& one = j.edges[static_cast<size_t>(e1)];
  const bool east = j.nodes[static_cast<size_t>(one.a)].x < j.nodes[static_cast<size_t>(one.b)].x;
  one.lf = east ? 1 : 0;
  one.lb = east ? 0 : 1;
  // (the median lies on its left as it is driven: north)
  if (east) one.sl = 0;
  else one.sr = 0;
  one.f |= EF_DUAL;
  one.md = 1;
  const auto node = [&](double x, double z) {
    NodeJson n;
    n.x = x;
    n.z = z;
    n.t = CTRL_NONE;
    j.nodes.push_back(n);
    return static_cast<int>(j.nodes.size()) - 1;
  };
  const int P = node(0, -12), Q = node(100, -12), R = node(100, -70), S = node(-60, -12);
  const auto edge = [&](int a, int b, int lf, int lb) {
    EdgeJson e = one;
    e.a = a;
    e.b = b;
    e.p = {j.nodes[static_cast<size_t>(a)].x, 0, j.nodes[static_cast<size_t>(a)].z, j.nodes[static_cast<size_t>(b)].x, 0, j.nodes[static_cast<size_t>(b)].z};
    e.lf = lf;
    e.lb = lb;
    e.f &= ~EF_DUAL;
    e.md = 0;
    e.sl = e.sr = 2.2;
    e.ca = e.cb = 0;
    j.edges.push_back(e);
    return static_cast<int>(j.edges.size()) - 1;
  };
  const int e2 = edge(Q, P, 1, 0);
  j.edges[static_cast<size_t>(e2)].f |= EF_DUAL;
  j.edges[static_cast<size_t>(e2)].md = 1;
  j.edges[static_cast<size_t>(e2)].sl = 0;
  const int ps = edge(P, S, 1, 0), qr = edge(Q, R, 1, 1);
  const auto arm = [](int e) { return ArmJson{e, ROLE_NONE, -1, 0}; };
  j.nodes[static_cast<size_t>(P)].arms = {arm(e2), arm(ps)};
  j.nodes[static_cast<size_t>(Q)].arms = {arm(e2), arm(qr)};
  j.nodes[static_cast<size_t>(R)].arms = {arm(qr)};
  j.nodes[static_cast<size_t>(S)].arms = {arm(ps)};
}

void editorMergesCarriageways() {
  Place p(dualRoad);
  const int e1 = p.street(0, 0, 1, 0);
  const int n0 = static_cast<int>(p.town.json.nodes.size()) - 4;
  const int P = n0, Q = n0 + 1;
  const int e2 = static_cast<int>(p.town.json.edges.size()) - 3, ps = e2 + 1, qr = e2 + 2;
  const int A = p.edge(e1).a->id, B = p.edge(e1).b->id;
  const int armsA = arms(p, A), armsB = arms(p, B);
  CHECK(p.ed->carriagewayPartner(e1) == e2 && p.ed->carriagewayPartner(e2) == e1, "each carriageway finds the other (%d, %d)", p.ed->carriagewayPartner(e1), e2);
  CHECK(p.ed->carriagewayPartner(p.street(1, 1, 2, 1)) < 0, "a street both ways has none");
  const double w1 = p.edge(e1).width, w2 = p.edge(e2).width;
  p.select(e1);
  std::string why;
  CHECK(p.ed->mergeCarriageways(&why), "made one road (%s)", why.c_str());
  p.settle();
  const World& w = p.world();
  CHECK(!w.edges[e2], "the other carriageway is gone");
  const Edge* m = w.edges[e1];
  CHECK(m && m->lanesF == 1 && m->lanesB == 1, "one road with a lane each way (%d, %d)", m ? m->lanesF : -1, m ? m->lanesB : -1);
  CHECK(m && std::abs(m->width - (w1 + w2)) < 0.02 && m->median == 0 && !(m->flags & EF_DUAL), "as wide as both (%.2f), no median", m ? m->width : 0);
  CHECK(m && m->swL > 2 && m->swR > 2, "with the outer pavement of each (%.1f, %.1f)", m ? m->swL : 0, m ? m->swR : 0);
  CHECK(m && std::abs(m->a->z - 994) < 0.05 && std::abs(m->b->z - 994) < 0.05, "in the middle between them (%.2f, %.2f)", m ? m->a->z : 0, m ? m->b->z : 0);
  CHECK(!w.nodes[P] && !w.nodes[Q], "the other's junctions were made one with the road's");
  CHECK(w.edges[ps] && (w.edges[ps]->a->id == A || w.edges[ps]->b->id == A) && w.edges[qr] && (w.edges[qr]->a->id == B || w.edges[qr]->b->id == B), "the roads at them end at the road's junctions");
  CHECK(arms(p, A) == armsA + 1 && arms(p, B) == armsB + 1, "each of its junctions has a road more (%d, %d)", arms(p, A), arms(p, B));
  const LaneGraph::EdgeLanes* el = p.lanes->edgeLanes[e1];
  CHECK(el && el->fwd.size() == 1 && el->back.size() == 1, "its lanes: one each way");
  ed::RoadRegen* rr = p.ed->roadRegen();
  CHECK(rr && rr->masked(1050, 994), "the median is under the road's picture (masked)");
  const patch::Loaded* l = p.set->byId(p.ed->session.id);
  CHECK(l && l->doc->ops.size() >= 6, "the step: the other one deleted, junctions moved and made one, the line, the lanes (%zu)", l ? l->doc->ops.size() : 0);
  CHECK(p.ed->undo(), "undone");
  p.settle();
  CHECK(w.edges[e2] && w.nodes[P] && w.nodes[Q] && w.edges[e1] && w.edges[e1]->lanesB + w.edges[e1]->lanesF == 1 && std::abs(w.edges[e1]->a->z - 1000) < 0.01, "both carriageways again");
}

void editorAddsRoads() {
  Place p;
  const int streets = static_cast<int>(p.world().allEdges.size());
  // from the middle of a street of a row to the middle of the next row's: both are cut there
  const int lower = p.street(0, 1, 1, 1), upper = p.street(0, 2, 1, 2);
  CHECK(p.ed->addRoad({1050, 1100, 1050, 1150, 1050.5, 1200}, "street"), "a road drawn between two streets");
  p.settle();
  const World& w = p.world();
  const int road = p.set->firstEdge + 2;
  CHECK(static_cast<int>(w.allEdges.size()) == streets + 3, "the two streets cut, and the new road (%zu)", w.allEdges.size());
  const Edge* e = w.edges[road];
  CHECK(e && std::abs(e->len - 100) < 1 && e->a->arms.size() == 3 && e->b->arms.size() == 3, "100 m, from a junction of three roads to another");
  CHECK(e && p.lanes->edgeLanes[road] && p.lanes->edgeLanes[road]->fwd.size() == 1, "with lanes");
  CHECK(w.edges[lower] && w.edges[upper] && std::abs(w.edges[lower]->len - 50) < 0.5, "the streets' first parts end there");
  // the lanes' planner leads over it: from the lower street's start to the upper street's start
  {
    const std::vector<Connector*> way = p.lanes->route(*p.laneFrom(lower, 0, 1), *w.edges[upper]);
    bool over = false;
    for (const Connector* c : way) over = over || (c->to && c->to->edge && c->to->edge->id == road);
    CHECK(over, "a way leads over the new road (%zu steps)", way.size());
  }
  // a footway across a street into the block: the street is cut where it is crossed; a new end in the block
  CHECK(p.ed->addRoad({1150, 1150, 1150, 1250}, "footway"), "a footway drawn across a street");
  p.settle();
  const int foot = p.set->firstEdge + 4;
  CHECK(w.edges[foot] && w.edges[foot + 1] && (w.edges[foot]->no & NO_ALL) && w.edges[foot]->b->arms.size() == 4, "two pieces of footway, closed to what drives, meeting the street at a junction of four");
  CHECK(w.edges[foot + 1] && w.edges[foot + 1]->b->arms.size() == 1, "its far end is an end of its own");
  CHECK(w.edges[foot] && w.edges[foot]->swL >= 1 && w.edges[foot]->swR >= 1 && w.edges[foot]->xl && w.edges[foot]->xl->k == KERB_FLUSH, "walked on both halves, level (people walk pavements)");
  // too short
  std::string why;
  CHECK(!p.ed->addRoad({1150, 1150, 1151, 1150}, "street", &why) && why == "short", "a road of a metre is none");
  while (p.ed->undo()) p.settle();
  CHECK(static_cast<int>(w.allEdges.size()) == streets && !w.edges[road] && !w.edges[foot], "undone: the town's streets only (%zu)", w.allEdges.size());
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  applierTakesAway();
  applierCuts();
  applierJoinsAndWelds();
  applierShapesAndAdds();
  editorDeletes();
  editorReshapes();
  editorCutsJoinsWelds();
  editorMergesCarriageways();
  editorAddsRoads();
  if (failures) {
    std::printf("road_structure_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("road_structure_test: ok");
  return 0;
}
