// SPDX-License-Identifier: AGPL-3.0-only
// LINK: world core platform geo
/**
 * Roads and junctions changed while they are loaded (World::replaceBegin / replaceEnd,
 * MapLoader::edit – docs/EDITOR.md 6.2): after a change the world, and the lanes that follow
 * it, are what a world made from the changed records at once is – for a road whose lanes
 * change, for a junction's record, for a road taken away, for a new road; whoever listens is
 * told what went before what came.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "platform/native/native.h"
#include "town.h"
#include "world/lanes.h"
#include "world/loader.h"
#include "world/worldjson.h"

using namespace fs;

namespace {

/** everything that can be asked of a world and its lanes, as text: two worlds that are the same say the same */
std::string describe(World& world, const LaneGraph& lanes) {
  std::string out;
  char buf[256];
  std::map<int, const Node*> nodes;
  for (const Node* n : world.allNodes) nodes[n->id] = n;
  for (const auto& [id, n] : nodes) {
    std::snprintf(buf, sizeof buf, "n%d stub=%d ctrl=%d arms=%zu ring=%zu:", id, n->stub, n->ctrl, n->arms.size(), n->shape ? n->shape->ring.size() : 0);
    out += buf;
    for (const Arm* a : n->arms) {
      std::snprintf(buf, sizeof buf, " e%d/%d r%d a%d x%d %.3f %.3f", a->edge->id, a->idx, a->role, a->isApproach, a->isExit, a->ang, a->stopS);
      out += buf;
    }
    if (n->shape)
      for (double v : n->shape->ring) {
        std::snprintf(buf, sizeof buf, " %.2f", v);
        out += buf;
      }
    out += "\n";
  }
  std::map<int, const Edge*> edges;
  for (const Edge* e : world.allEdges) edges[e->id] = e;
  for (const auto& [id, e] : edges) {
    const LaneGraph::EdgeLanes* el = lanes.edgeLanes[id];
    std::snprintf(buf, sizeof buf, "e%d %d-%d lanes %d/%d w%.2f max %.0f/%.0f sw %.1f/%.1f len %.2f graph %zu/%zu\n", id, e->a->id, e->b->id, e->lanesF, e->lanesB, e->width, e->maxF, e->maxB,
                  e->swL, e->swR, e->len, el ? el->fwd.size() : 0, el ? el->back.size() : 0);
    out += buf;
  }
  // the ground under a grid of places: which road, which junction, how high
  SurfaceHit hit;
  for (double x = -20; x <= 320; x += 17) {
    for (double z = -20; z <= 320; z += 13) {
      const bool on = world.surfaceAt(x, z, 101, hit);
      std::snprintf(buf, sizeof buf, "%d:%d:%d:%.2f ", on, on && hit.edge ? hit.edge->id : -1, on && hit.node ? hit.node->id : -1, on ? hit.y : 0.0);
      out += buf;
    }
  }
  std::snprintf(buf, sizeof buf, "\nlanes %zu connectors %zu crossings %zu\n", static_cast<size_t>(lanes.lanes.count()), lanes.connectors.size(), world.crossings.size());
  // (connectors keep their numbers with gaps: count those that are there)
  size_t live = 0;
  for (const Connector* c : lanes.connectors)
    if (c) live++;
  out += buf;
  out += "live " + std::to_string(live) + "\n";
  return out;
}

struct Following {
  LaneGraph* lanes;
  std::vector<std::string> told;
  void gone(const WorldChange& c) {
    told.push_back("gone " + std::to_string(c.edges.size()) + " " + std::to_string(c.nodes.size()));
    for (Node* n : c.nodes) lanes->removeNode(*n);
    for (Edge* e : c.edges) lanes->removeEdge(*e);
  }
  void came(const WorldChange& c) {
    told.push_back("came " + std::to_string(c.edges.size()) + " " + std::to_string(c.nodes.size()));
    for (Edge* e : c.edges) lanes->addEdge(*e);
    for (Node* n : c.nodes) lanes->completeNode(*n);
  }
};

TownOptions options() {
  TownOptions o;
  o.cols = 4;
  o.rows = 4;
  o.pavement = 2;
  o.oneWay = {{2, 1, 3, 1}};
  o.lights = {{1, 1}};
  o.bans = {{0, 2, 1, 2, 1, 3}};
  return o;
}

/** a world made at once from the records (the measure of everything below) */
std::string fresh(const WorldJson& json) {
  World world(json);
  LaneGraph lanes(world);
  return describe(world, lanes);
}

}  // namespace

int main() {
  // --- a road gets a second lane each way and loses a pavement; another becomes one-way ---
  {
    Town town = makeTown(options());
    World& world = *town.world;
    Following f{town.lanes.get(), {}};
    const std::string before = describe(world, *town.lanes);
    assert(before == fresh(town.json));
    WorldJson json = town.json;
    const int wide = town.street(1, 1, 2, 1), oneWay = town.street(0, 0, 1, 0);
    json.edges[static_cast<size_t>(wide)].lf = 2;
    json.edges[static_cast<size_t>(wide)].lb = 2;
    json.edges[static_cast<size_t>(wide)].w = 13;
    json.edges[static_cast<size_t>(wide)].sl = 0;
    json.edges[static_cast<size_t>(wide)].mf = 30;
    json.edges[static_cast<size_t>(oneWay)].lb = 0;
    WorldChunkJson put;
    put.edges = {{wide, json.edges[static_cast<size_t>(wide)]}, {oneWay, json.edges[static_cast<size_t>(oneWay)]}};
    const uint64_t removals = world.removals;
    const WorldChange gone = world.replaceBegin(put);
    assert(gone.edges.size() == 2 && gone.nodes.size() == 4 && world.removals == removals + 1);
    // (what went can still be looked at)
    assert(gone.edges[0]->id == wide && gone.edges[0]->lanesF == 1 && !world.edges[wide]);
    f.gone(gone);
    const WorldChange came = world.replaceEnd();
    assert(came.edges.size() == 2 && came.nodes.size() == 4);
    f.came(came);
    assert(world.edges[wide]->lanesF == 2 && world.edges[wide]->maxF == 30 && world.edges[oneWay]->lanesB == 0);
    const std::string after = describe(world, *town.lanes);
    assert(after != before);
    // the bans and crossings of a map in one piece travel beside the roads: the world made at once gets them the same way
    assert(after == fresh(json));

    // … and back again: the world it was
    WorldChunkJson back;
    back.edges = {{wide, town.json.edges[static_cast<size_t>(wide)]}, {oneWay, town.json.edges[static_cast<size_t>(oneWay)]}};
    f.gone(world.replaceBegin(back));
    f.came(world.replaceEnd());
    assert(describe(world, *town.lanes) == before);
  }

  // --- a junction's record: its lights go, the roads keep their order ---
  {
    Town town = makeTown(options());
    World& world = *town.world;
    Following f{town.lanes.get(), {}};
    WorldJson json = town.json;
    const int at = town.node(1, 1);
    NodeJson& n = json.nodes[static_cast<size_t>(at)];
    assert(n.t == CTRL_SIGNALS && world.nodes[at]->ctrl == CTRL_SIGNALS);
    n.t = CTRL_RBL;
    n.sc = -1;
    for (ArmJson& a : n.arms) {
      a.g = -1;
      a.r = ROLE_RBL;
    }
    WorldChunkJson put;
    put.nodes = {{at, n}};
    const WorldChange gone = world.replaceBegin(put);
    assert(gone.edges.empty() && gone.nodes.size() == 1 && gone.nodes[0]->stub);
    f.gone(gone);
    const WorldChange came = world.replaceEnd();
    assert(came.edges.empty() && came.nodes.size() == 1 && !came.nodes[0]->stub);
    f.came(came);
    assert(world.nodes[at]->ctrl == CTRL_RBL && world.nodes[at]->arms[0]->role == ROLE_RBL && world.nodes[at]->arms[0]->sg == -1);
    assert(describe(world, *town.lanes) == fresh(json));
    // what the world knows of a junction is the record it was made from (its stop lines at least as far out as the cuts)
    {
      const NodeJson back = world.nodeRecord(*world.nodes[at]);
      assert(back.t == n.t && back.sc == n.sc && back.x == n.x && back.z == n.z && back.fr == n.fr && back.arms.size() == n.arms.size());
      for (size_t k = 0; k < n.arms.size(); k++) assert(back.arms[k].e == n.arms[k].e && back.arms[k].r == n.arms[k].r && back.arms[k].g == n.arms[k].g && back.arms[k].sl >= n.arms[k].sl);
      // … and a junction made from it again is the same junction
      WorldChunkJson again;
      again.nodes = {{at, back}};
      const std::string was = describe(world, *town.lanes);
      f.gone(world.replaceBegin(again));
      f.came(world.replaceEnd());
      assert(describe(world, *town.lanes) == was);
    }
  }

  // --- a road is taken away: its junctions are made whole again without it; a dead end's far junction goes with it ---
  {
    TownOptions o = options();
    o.deadEnd = 80;
    Town town = makeTown(o);
    World& world = *town.world;
    Following f{town.lanes.get(), {}};
    const int gone1 = town.street(2, 2, 3, 2);
    const size_t edgesBefore = world.allEdges.size(), nodesBefore = world.allNodes.size();
    const int a = world.edges[gone1]->a->id, b = world.edges[gone1]->b->id;
    const size_t armsA = world.nodes[a]->arms.size(), armsB = world.nodes[b]->arms.size();
    const size_t frA = world.nodes[a]->fr.size();
    f.gone(world.replaceBegin(WorldChunkJson(), {gone1}));
    f.came(world.replaceEnd());
    assert(!world.edges[gone1] && world.allEdges.size() == edgesBefore - 1 && world.allNodes.size() == nodesBefore);
    assert(world.nodes[a]->arms.size() == armsA - 1 && world.nodes[b]->arms.size() == armsB - 1 && !world.nodes[a]->stub && world.nodes[a]->shape);
    assert(world.nodes[a]->fr.size() == frA - 1);
    for (const Arm* arm : world.nodes[a]->arms) assert(arm->edge->id != gone1 && arm->idx >= 0 && static_cast<size_t>(arm->idx) < armsA - 1);
    // nothing leads over it any more, and no lane is left of it
    assert(!town.lanes->edgeLanes[gone1]);
    for (const Connector* c : town.lanes->connectors)
      if (c) assert(c->from->edge->id != gone1 && c->to->edge->id != gone1);
    SurfaceHit hit;
    const double mx = (world.nodes[a]->x + world.nodes[b]->x) / 2, mz = (world.nodes[a]->z + world.nodes[b]->z) / 2;
    assert(!world.surfaceAt(mx, mz, 101, hit));
    // the same again from a world that never had the road: by its lanes and connectors
    {
      size_t live = 0;
      for (const Connector* c : town.lanes->connectors)
        if (c) live++;
      TownOptions without = o;
      without.missing = {{2, 2, 3, 2}};
      const Town other = makeTown(without);
      size_t otherLive = 0;
      for (const Connector* c : other.lanes->connectors)
        if (c) otherLive++;
      assert(town.lanes->lanes.count() == other.lanes->lanes.count() && live == otherLive);
    }
    // the cul-de-sac: its far end has no other road and goes with it
    const Edge* dead = nullptr;
    for (const Edge* e : world.allEdges)
      if (e->b->arms.size() == 1 && std::abs(e->len - 80) < 1) dead = e;
    assert(dead);
    const int deadId = dead->id, endId = dead->b->id;
    f.gone(world.replaceBegin(WorldChunkJson(), {deadId}));
    f.came(world.replaceEnd());
    assert(!world.edges[deadId] && !world.nodes[endId] && world.allNodes.size() == nodesBefore - 1);
  }

  // --- a new road between two junctions that had none (their records say where it joins) ---
  {
    TownOptions o = options();
    o.missing = {{2, 2, 3, 2}};
    Town town = makeTown(o);
    const Town whole = makeTown(options());
    World& world = *town.world;
    Following f{town.lanes.get(), {}};
    // (the town with the street has it as its last-but-… road: take its record and the two junctions' from there)
    const int id = whole.street(2, 2, 3, 2);
    const int a = whole.node(2, 2), b = whole.node(3, 2);
    const int newId = static_cast<int>(town.json.edges.size()) + 7;
    EdgeJson e = whole.json.edges[static_cast<size_t>(id)];
    NodeJson na = whole.json.nodes[static_cast<size_t>(a)], nb = whole.json.nodes[static_cast<size_t>(b)];
    // (the other roads have other numbers in the town without it: by where they lead)
    const auto renumber = [&](NodeJson& n, int self) {
      for (ArmJson& arm : n.arms) {
        if (arm.e == id) {
          arm.e = newId;
          continue;
        }
        const EdgeJson& old = whole.json.edges[static_cast<size_t>(arm.e)];
        const int other = old.a == self ? old.b : old.a;
        arm.e = town.byKey.at(Town::key(self, other));
      }
    };
    renumber(na, a);
    renumber(nb, b);
    WorldChunkJson put;
    put.edges = {{newId, e}};
    put.nodes = {{a, na}, {b, nb}};
    const size_t lanesBefore = town.lanes->lanes.count();
    f.gone(world.replaceBegin(put));
    const WorldChange came = world.replaceEnd();
    f.came(came);
    assert(came.edges.size() == 1 && came.nodes.size() == 2 && world.edges[newId] && world.edges[newId]->a->id == a);
    assert(world.nodes[a]->arms.size() == whole.world->nodes[a]->arms.size());
    assert(town.lanes->lanes.count() == lanesBefore + 2 && town.lanes->lanes.count() == whole.lanes->lanes.count());
    SurfaceHit hit;
    assert(world.surfaceAt((world.nodes[a]->x + world.nodes[b]->x) / 2, (world.nodes[a]->z + world.nodes[b]->z) / 2, 101, hit) && hit.edge && hit.edge->id == newId);
    assert(f.told.size() == 2 && f.told[0] == "gone 0 2" && f.told[1] == "came 1 2");
  }

  // --- through the loader: the listeners hear what went, then what came ---
  {
    Town town = makeTown(options());
    // (a loader over a world of its own: what `open` makes of a map in one piece)
    auto world = std::make_unique<World>(town.json);
    World& w = *world;
    TileGrid grid;
    auto map = std::make_shared<MapLoader>(nullptr, std::move(world), grid, std::nullopt);
    LaneGraph lanes(w);
    Following f{&lanes, {}};
    map->listen(MapListener{[&f](const WorldChange& c) { f.came(c); }, [&f](const WorldChange& c) { f.gone(c); }});
    const int road = town.street(1, 1, 2, 1);
    EdgeJson e = town.json.edges[static_cast<size_t>(road)];
    e.mf = e.mb = 30;
    WorldChunkJson put;
    put.edges = {{road, e}};
    const WorldChange came = map->edit(put);
    assert(came.edges.size() == 1 && came.edges[0]->maxF == 30);
    assert(f.told.size() == 2 && f.told[0] == "gone 1 2" && f.told[1] == "came 1 2");
    WorldJson json = town.json;
    json.edges[static_cast<size_t>(road)] = e;
    assert(describe(w, lanes) == fresh(json));
    // a change that changes nothing that is there tells nobody
    f.told.clear();
    map->edit(WorldChunkJson());
    assert(f.told.empty());
  }

  std::puts("world_edit_test: ok");
  return 0;
}
