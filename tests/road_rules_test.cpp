// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The road tool, part one (slice S2 of docs/EDITOR.md: src/editor/tools/road.h and what follows a road's
 * record through the game) – on the test town, served in a piece of the map as the real one is:
 *
 *  - what a change of the inspector sets (a zone brings its limit, a direction taken away gives its lanes
 *    to the other, lanes share the width), bit by bit for the flags;
 *  - several roads selected (a tap that adds, "to the junctions", "the whole street"), one change for
 *    all of them as one step, undone as one;
 *  - the applier's bit keys ("f&256") and what a patch says of them in its file;
 *  - and that the world follows at once: the lanes and their limits, the traffic (nobody drives into a
 *    closed road or against a one-way street, cars on a road that changed go), the people on foot (none on
 *    the pavements of a road forbidden to them), the rule monitor's limit (the roundel of the HUD), the
 *    lanes' own way planner and the navigation (a way round a road that was closed while it was followed),
 *    the route planner's network (world/routeoverlay.h).
 *
 * (No "LINK" line: the editor needs every layer.)
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/road.h"
#include "game/nav.h"
#include "patch/apply.h"
#include "patch/attach.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "render/tiles.h"
#include "sim/follow.h"
#include "sim/pedestrians.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "town.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
#include "world/grid.h"
#include "world/loader.h"
#include "world/routeoverlay.h"
#include "world/tilefmt.h"
#include "world/worldjson.h"
#include "worldgen/meshacc.h"

using namespace fs;
using namespace fs::ed;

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

const char* const BUILD = "2026-11-12T10:00:00.000Z";
const double TDT = 1.0 / 30;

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
std::shared_ptr<MemoryFiles> townFiles(Town& town) {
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
  std::unique_ptr<Editor> ed;
  int changes = 0;

  Place() {
    TownOptions o;
    o.pavement = 2.2;
    town = makeTown(o);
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
    EditorHost h;
    h.tiles = tiles.get();
    h.map = map;
    h.patches = set;
    h.game = "2.2.0-test";
    h.netChanged = [this] { changes++; };
    ed = std::make_unique<Editor>(std::move(h));
  }

  World& world() { return map->world; }
  const Edge& edge(int id) { return *map->world.edges[id]; }
  /** the street between two grid points */
  int street(int i0, int j0, int i1, int j1) { return town.street(i0, j0, i1, j1); }
  void select(int id) {
    const Edge& e = edge(id);
    PolySample s;
    samplePolyline(e.pl, e.len / 2, s);
    ed->select(edgeThing(e, s.x, s.y, s.z));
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

PlayerState nobody() {
  PlayerState p;
  p.x = 1150;
  p.y = 100;
  p.z = 1150;
  p.length = 0.6;
  p.width = 0.6;
  p.onFoot = true;
  return p;
}

bool has(const std::optional<std::vector<int>>& ways, int edge) {
  if (!ways) return false;
  for (int w : *ways)
    if ((w >> 1) == edge) return true;
  return false;
}

// --- what a change sets -------------------------------------------------------------------------------

void whatAChangeSets() {
  Town town = makeTown();
  const Edge& e = *town.world->edges[0];
  const Json rec = roadRecord(e);
  CHECK(rec.at("lf").number == 1 && rec.at("lb").number == 1 && rec.at("dir").number == 0 && rec.at("closed").number == 0 && rec.at("f&256").number == 1 && rec.at("f&16").number == 0 && rec.at("no&32").number == 0, "a street's record: %s",
        rec.stringify().c_str());
  const double w = rec.at("w").number;
  Json c = roadChange(rec, "dir", Json(1));
  CHECK(c.at("lf").isNull() && c.at("lb").number == 0 && std::abs(c.at("lw").number - w) < 0.011, "one way: the other direction's lane goes, the lane has the whole width: %s", c.stringify().c_str());
  Json one = rec;
  roadChanged(one, c);
  CHECK(one.at("dir").number == 1 && one.at("lb").number == 0, "the record follows");
  c = roadChange(one, "dir", Json(2));
  CHECK(c.at("lf").number == 0 && c.at("lb").number == 1 && c.at("lw").isNull(), "turned round: %s", c.stringify().c_str());
  c = roadChange(one, "dir", Json(0));
  CHECK(c.at("lb").number == 1 && std::abs(c.at("lw").number - w / 2) < 0.011 && c.at("mb").isNull(), "both directions again: %s", c.stringify().c_str());
  CHECK(roadChange(rec, "dir", Json(0)).object.size() == 0, "what is so already changes nothing");
  c = roadChange(rec, "z", Json(30));
  CHECK(c.at("z").number == 30 && c.at("mf").number == 30 && c.at("mb").number == 30, "a zone brings its limit: %s", c.stringify().c_str());
  Json zone = rec;
  roadChanged(zone, c);
  c = roadChange(zone, "z", Json(0));
  CHECK(c.at("z").number == 0 && c.at("mf").number == 50 && c.at("mb").number == 50, "out of the zone in a town: 50 again (%s)", c.stringify().c_str());
  zone.set("f&256", Json(0));
  CHECK(roadChange(zone, "z", Json(0)).at("mf").number == 100, "outside a town: 100");
  c = roadChange(rec, "lf", Json(2));
  CHECK(c.at("lf").number == 2 && std::abs(c.at("lw").number - w / 3) < 0.011 && c.at("lb").isNull(), "a lane more: three share the width (%s)", c.stringify().c_str());
  CHECK(roadChange(one, "lf", Json(0)).object.size() == 0, "a road without a lane is not made");
  c = roadChange(rec, "closed", Json(1));
  CHECK(c.object.size() == 1 && c.at("no&1").number == 1, "closed is a bit: %s", c.stringify().c_str());
  CHECK(roadChange(rec, "_in", Json(3)).object.size() == 0 && roadChange(rec, "nothing", Json(3)).object.size() == 0, "what is no member is not set");
}

// --- the applier's bit keys ---------------------------------------------------------------------------

void bitKeys() {
  Place p;
  const int id = p.street(1, 0, 2, 0);
  p.select(id);
  const int flags = p.edge(id).flags;
  CHECK((flags & EF_URBAN) != 0 && (flags & EF_LIT) == 0, "the street is in the town, without lamps");
  CHECK(p.change("f&16", Json(1)), "lit");
  CHECK(p.edge(id).flags == (flags | EF_LIT), "the one bit is set, the others are as they were (%d, %d)", p.edge(id).flags, flags);
  CHECK(p.change("f&256", Json(0)), "not built-up");
  CHECK(p.edge(id).flags == ((flags | EF_LIT) & ~EF_URBAN), "the other bit is cleared (%d)", p.edge(id).flags);
  CHECK(p.change("no&4", Json(1)) && p.change("no&32", Json(1)), "no lorries, nobody on foot");
  CHECK(p.edge(id).no == (NO_HGV | NO_PEDESTRIAN), "both bits (%d)", p.edge(id).no);
  const std::shared_ptr<patch::PatchDoc> doc = p.ed->session.doc(true);
  CHECK(doc->ops.size() == 1 && doc->ops[0].v.at("f&16").number == 1 && doc->ops[0].v.at("f&256").number == 0 && doc->ops[0].was.at("f&256").number == 1 && doc->ops[0].v.at("no&4").number == 1,
        "the patch names the bits: %s", patch::patchText(*doc).c_str());
  // a map whose build gave the street another flag meanwhile: the patch changes its own bits only, and says "applied"
  {
    WorldChunkJson chunk;
    EdgeJson e = p.town.json.edges[static_cast<size_t>(id)];
    e.f = EF_URBAN | EF_BRIDGE;
    chunk.edges.push_back({id, e});
    patch::PatchSet other;
    other.generated = BUILD;
    other.add(doc);
    other.applyNet(chunk);
    CHECK(chunk.edges[0].second.f == (EF_BRIDGE | EF_LIT) && chunk.edges[0].second.no == (NO_HGV | NO_PEDESTRIAN), "the other flag is kept: %d", chunk.edges[0].second.f);
    CHECK(other.count(patch::OpState::Applied) == 1 && other.netTouched.count(id) == 1, "%s", other.reportText().c_str());
  }
  CHECK(p.ed->undo() && p.ed->undo(), "two steps back");
  p.settle();
  CHECK(p.edge(id).no == 0 && p.edge(id).flags == ((flags | EF_LIT) & ~EF_URBAN), "the bits of those steps are as before");
}

// --- several roads at once ----------------------------------------------------------------------------

void severalRoads() {
  Place p;
  const int a = p.street(0, 1, 1, 1), b = p.street(1, 1, 2, 1), c = p.street(2, 1, 3, 1), other = p.street(1, 0, 1, 1);
  p.select(a);
  CHECK(p.ed->selectedCount() == 1 && p.ed->all().size() == 1, "one road");
  CHECK(p.ed->selectConnected(false) == 0, "to the junctions: a street between two crossings is alone");
  CHECK(p.ed->selectConnected(true) == 2 && p.ed->selectedCount() == 3, "the whole street: the three of its row (%zu)", p.ed->selectedCount());
  bool all = true;
  for (int id : {a, b, c}) {
    bool in = false;
    for (const Thing& t : p.ed->all()) in = in || t.ref.n == id;
    all = all && in;
  }
  CHECK(all, "these three");
  CHECK(p.ed->common("mf").number == 50 && p.ed->common("n").asStr() == "Row 1", "what they share");
  // a tap that adds: one more, and out again
  p.ed->adding = true;
  const Edge& o = p.edge(other);
  PolySample s;
  samplePolyline(o.pl, o.len / 2, s);
  // (no tiles in this test: the tap's work done by hand – the road found is added as the tap adds it)
  p.ed->others.push_back(*p.ed->selected);
  p.ed->selected = edgeThing(o, s.x, s.y, s.z);
  CHECK(p.ed->selectedCount() == 4 && p.ed->common("n").isNull(), "four roads of two names: mixed");
  p.ed->selected = p.ed->others.back();
  p.ed->others.pop_back();
  p.ed->adding = false;

  CHECK(p.change("z", Json(30)), "zone 30 for the street");
  CHECK(p.ed->session.cursor == 1 && p.ed->session.steps[0].ops.size() == 3 && p.ed->session.steps[0].label == "ed.step.setMany", "one step of three operations");
  for (int id : {a, b, c}) CHECK(p.edge(id).zone == 30 && p.edge(id).maxF == 30 && p.edge(id).maxB == 30, "road %d: zone %d, %.0f", id, p.edge(id).zone, p.edge(id).maxF);
  CHECK(p.edge(other).zone == 0 && p.edge(other).maxF == 50, "the street across is not touched");
  CHECK(p.ed->selectedCount() == 3 && p.ed->common("z").number == 30 && p.ed->common("mf").number == 30, "the selection stays and shows it");
  // one of them differs now: "mixed", and a change brings them together again
  p.select(b);
  CHECK(p.change("mf", Json(20)), "one of them slower");
  p.select(a);
  p.ed->selectConnected(true);
  CHECK(p.ed->common("mf").isNull() && p.ed->common("mb").number == 30, "mixed in one direction");
  CHECK(p.change("mf", Json(30)), "all the same again");
  CHECK(p.ed->session.steps.back().ops.size() == 1 && p.edge(b).maxF == 30, "only the one that differed was changed");
  CHECK(p.ed->undo() && p.ed->undo() && p.ed->undo(), "three steps back");
  p.settle();
  for (int id : {a, b, c}) CHECK(p.edge(id).zone == 0 && p.edge(id).maxF == 50, "road %d is as it was", id);
  CHECK(p.ed->redo(), "and the zone again");
  p.settle();
  for (int id : {a, b, c}) CHECK(p.edge(id).zone == 30, "road %d in the zone", id);

  // "to the junctions": through a joint where only the record changes
  {
    Town town = makeTown();
    // (the first column's street cut in two by a junction of two arms: grid point (0, 1) with its row's street taken away)
    TownOptions o;
    o.missing = {{0, 1, 1, 1}};
    Town cut = makeTown(o);
    // (… and round the town's corner, a joint of two roads as well, to the first junction of the first row)
    const Edge& first = *cut.world->edges[cut.street(0, 1, 0, 2)];
    const std::vector<const Edge*> run = connectedRoads(first, false);
    bool joint = false, corner = false, beyond = false;
    for (const Edge* e : run) {
      joint = joint || e->id == cut.street(0, 0, 0, 1);
      corner = corner || e->id == cut.street(0, 0, 1, 0);
      beyond = beyond || e->id == cut.street(0, 2, 0, 3) || e->id == cut.street(1, 0, 2, 0);
    }
    CHECK(run.size() == 3 && joint && corner && !beyond, "on through the joints to the next junctions (%zu roads)", run.size());
    CHECK(connectedRoads(*town.world->edges[town.street(1, 0, 2, 0)], false).size() == 1, "not through a real junction");
  }
}

// --- the world follows ---------------------------------------------------------------------------------

void theWorldFollows() {
  Place p;
  const int from = p.street(0, 1, 1, 1), mid = p.street(1, 1, 2, 1), to = p.street(2, 1, 3, 1);
  const int start = p.wayFrom(from, 0, 1);
  CHECK(has(quickestToEdge(p.graph, start, to), mid), "the way along the row leads through its middle street");

  // the limit: the lanes, the rule monitor (what the HUD's roundel shows), the planner's network
  p.select(mid);
  CHECK(p.change("mf", Json(30)) && p.change("mb", Json(30)), "30 in both directions");
  CHECK(p.changes == 2, "the host was told (%d)", p.changes);
  for (const Lane* l : p.lanes->edgeLanes[mid]->fwd) CHECK(std::abs(l->limit - 30 / 3.6) < 1e-9, "the lane's limit: %.2f", l->limit);
  CHECK(std::abs(p.graph.secs[static_cast<size_t>(mid) * 2] - 100 / (30 / 3.6)) < 0.5 && p.overlay->has(mid), "the planner's network has it: %.1f s", p.graph.secs[static_cast<size_t>(mid) * 2]);
  {
    const Lane* lane = p.laneFrom(mid, 1, 1);
    PolySample s;
    lanePoint(*lane, lane->len / 2, s);
    PlayerSnapshot snap;
    snap.x = s.x;
    snap.y = s.y;
    snap.z = s.z;
    snap.yaw = std::atan2(-s.tx, -s.tz);
    snap.seatbelt = true;
    snap.length = 4.3;
    snap.front = 2.15;
    for (int i = 0; i < 10; i++) p.rules->update(TDT, snap, {});
    CHECK(p.rules->context.limit == 30, "the rule monitor's limit there: %.0f", p.rules->context.limit);
    // shut to lorries: a car may, a lorry is told
    CHECK(p.change("no&4", Json(1)), "no lorries");
    int faults = 0;
    p.rules->onViolation = [&faults](const Violation& v) {
      if (v.id == "accessPrivate") faults++;
    };
    const auto drivesIn = [&] {
      // (from the street before, so that the road is entered anew)
      const Lane* before = p.laneFrom(from, 0, 1);
      PolySample b;
      lanePoint(*before, before->len / 2, b);
      PlayerSnapshot at = snap;
      at.x = b.x;
      at.z = b.z;
      for (int i = 0; i < 5; i++) p.rules->update(TDT, at, {});
      const Lane* now = p.laneFrom(mid, 1, 1);
      lanePoint(*now, now->len / 2, b);
      at.x = b.x;
      at.z = b.z;
      for (int i = 0; i < 5; i++) p.rules->update(TDT, at, {});
    };
    drivesIn();
    CHECK(faults == 0, "a car may drive there (%d)", faults);
    p.rules->noUse |= NO_HGV;
    drivesIn();
    CHECK(faults == 1, "a lorry may not (%d)", faults);
    p.rules->onViolation = nullptr;
    p.change("no&4", Json(0));
  }

  // the traffic: cars drive on the street – one way, none against it; closed, none at all
  p.traffic->targetCount = 40;
  if (p.traffic->crowd) p.traffic->crowd->target = 0;
  const PlayerState player = nobody();
  const auto run = [&](double seconds, int& onIt, int& against) {
    onIt = against = 0;
    for (double t = 0; t < seconds; t += TDT) {
      p.signals->update(TDT);
      p.traffic->update(TDT, player);
      for (const TrafficCar* car : p.traffic->cars) {
        if (!car->lane || car->conn || car->lane->edge->id != mid) continue;
        onIt++;
        if (car->lane->dir < 0) against++;
      }
    }
  };
  int onIt = 0, against = 0;
  run(60, onIt, against);
  CHECK(onIt > 0 && against > 0, "cars use the street in both directions (%d, %d against a → b)", onIt, against);
  CHECK(p.change("dir", Json(1)), "one way");
  CHECK(p.edge(mid).lanesB == 0 && p.lanes->edgeLanes[mid]->back.empty() && p.lanes->edgeLanes[mid]->fwd.size() == 1, "one lane, a → b");
  CHECK(p.graph.len[static_cast<size_t>(mid) * 2 + 1] == 0 && p.graph.len[static_cast<size_t>(mid) * 2] > 0, "the planner's network: one way");
  for (const TrafficCar* car : p.traffic->cars) CHECK(car->conn || !car->lane || car->lane->edge == &p.edge(mid) || car->lane->edge->id != mid, "no car is left on the road that went");
  run(60, onIt, against);
  CHECK(onIt > 0 && against == 0, "cars drive along it, none against it (%d, %d)", onIt, against);
  {
    // the other way round the block now
    const int back = p.wayFrom(to, 3, 1);
    const std::optional<std::vector<int>> way = quickestToEdge(p.graph, back, from);
    CHECK(way && !has(way, mid), "against the one-way street the planner leads round");
    const std::vector<Connector*> path = p.lanes->route(*p.laneFrom(to, 3, 1), p.edge(from));
    bool through = false;
    for (const Connector* c : path) through = through || c->to->edge->id == mid;
    CHECK(!path.empty() && !through, "and so do the lanes");
  }

  // the navigation: on its way through the street when it is closed – a way round from where the car is
  Navigator nav(*p.lanes);
  nav.net = &p.graph;
  Lane* lane = p.laneFrom(from, 0, 1);
  CHECK(nav.setGoal(const_cast<Edge*>(&p.edge(to)), lane) && nav.route, "a way to the end of the row");
  {
    bool through = false;
    for (const Lane* l : *nav.routeLanes) through = through || l->edge->id == mid;
    CHECK(through, "through the middle street");
  }
  p.ed.reset();
  {
    EditorHost h;
    h.tiles = p.tiles.get();
    h.map = p.map;
    h.patches = p.set;
    h.netChanged = [&] { nav.worldChanged(p.world()); };
    p.ed = std::make_unique<Editor>(std::move(h));
    p.ed->restore();
  }
  p.select(mid);
  CHECK(p.change("closed", Json(1)), "closed");
  CHECK((p.edge(mid).no & NO_ALL) != 0 && !LaneGraph::drivable(p.edge(mid), false), "nothing drives there");
  CHECK(nav.busy() && nav.goal == &p.edge(to) && nav.routeLanes->empty(), "the navigation keeps its goal and forgets its way");
  lane = p.laneFrom(from, 0, 1);
  nav.update(TDT, lane, 10, 1050, 1100);
  {
    bool through = false;
    for (const Lane* l : *nav.routeLanes) through = through || l->edge->id == mid;
    CHECK(nav.route && nav.routeLanes->size() > 3 && !through, "a way round the closed street (%zu lanes)", nav.routeLanes->size());
  }
  CHECK(!has(quickestToEdge(p.graph, p.wayFrom(from, 0, 1), to), mid), "the planner's network leads round as well");
  run(60, onIt, against);
  CHECK(onIt == 0, "no car on the closed street (%d)", onIt);
  CHECK(p.ed->undo(), "open again");
  p.settle();
  run(60, onIt, against);
  CHECK(onIt > 0, "and the cars are back (%d)", onIt);
}

void peopleFollow() {
  Place p;
  const int mid = p.street(1, 1, 2, 1);
  p.traffic->targetCount = 0;
  p.traffic->crowd->clock = [] { return 12.0; };
  p.traffic->crowd->target = 120;
  const PlayerState player = nobody();
  // people beside the street's own stretch (not at the corners of its junctions)
  const auto beside = [&] {
    const Edge& e = p.edge(mid);
    int n = 0;
    PolyProjection at;
    for (const Walker* w : p.traffic->crowd->people()) {
      projectOnPolyline(e.pl, w->x, w->z, at);
      if (at.s > 15 && at.s < e.len - 15 && std::sqrt(at.d2) < e.width / 2 + std::max(e.swL, e.swR) + 0.3) n++;
    }
    return n;
  };
  double sum = 0;
  for (double t = 0; t < 40; t += TDT) {
    p.traffic->update(TDT, player);
    if (t > 10) sum += beside() * TDT;
  }
  CHECK(sum / 30 > 1, "people walk along the street (%.1f on average)", sum / 30);
  p.select(mid);
  CHECK(p.change("no&32", Json(1)), "nobody on foot");
  // (whoever walked beside one of them – a child, a friend – goes with the next steps)
  for (double t = 0; t < 1; t += TDT) p.traffic->update(TDT, player);
  CHECK(beside() == 0, "those who were there are gone (%d)", beside());
  sum = 0;
  for (double t = 0; t < 40; t += TDT) {
    p.traffic->update(TDT, player);
    sum += beside() * TDT;
  }
  CHECK(sum / 40 < 0.05, "and nobody comes (%.2f on average)", sum / 40);
  CHECK(p.traffic->crowd->people().size() > 20, "the others walk on (%zu)", p.traffic->crowd->people().size());
}

// --- the picture (R1): a changed cross-section is meshed anew ----------------------------------------

/** how far to each side of a road the vertices of a material reach in what was made anew (between its junctions): left, right */
std::array<double, 2> reachOf(const gen::TileSet& made, const Edge& e, int mat, bool mark = false) {
  std::array<double, 2> out = {0, 0};
  PolyProjection at;
  for (const auto& t : made.tiles) {
    const gen::MeshAcc& m = mark ? t->mark : t->ground;
    for (size_t i = 0; i * 3 + 2 < m.pos.size(); i++) {
      if (static_cast<int>(m.a8[i]) != mat) continue;
      projectOnPolyline(e.pl, m.pos[i * 3], m.pos[i * 3 + 2], at);
      if (at.s < e.cutA + 2 || at.s > e.len - e.cutB - 2 || at.d2 > 400) continue;
      if (at.off > 0) out[0] = std::max(out[0], at.off);
      else out[1] = std::max(out[1], -at.off);
    }
  }
  return out;
}

size_t paintOf(const gen::TileSet& made) {
  size_t n = 0;
  for (const auto& t : made.tiles) n += t->mark.idx.size() / 3;
  return n;
}

void thePicture() {
  Place p;
  const int mid = p.street(1, 1, 2, 1);
  p.select(mid);
  CHECK(!p.ed->roadRegen(), "nothing was made anew yet");
  CHECK(p.change("mf", Json(20)) && !p.ed->roadRegen(), "a limit does not show: no picture is made");
  const double w = p.edge(mid).width;
  const double walk = p.edge(mid).swL;
  CHECK(walk > 1 && p.edge(mid).swR > 1, "the street has pavements (%.1f m)", walk);
  CHECK(p.change("w", Json(w + 2)), "two metres wider");
  RoadRegen* rr = p.ed->roadRegen();
  CHECK(rr && rr->made(), "the picture was made anew");
  if (!rr || !rr->made()) return;
  CHECK(rr->junctions() == 2 && rr->roads() == 7, "the road, the junctions at its ends, the roads that meet there (%zu, %zu)", rr->roads(), rr->junctions());
  CHECK(std::abs(p.edge(mid).width - (w + 2)) < 1e-9 && std::abs(p.edge(mid).laneW - (w + 2) / 2) < 0.011, "the world's road is wider, its lanes share it");
  // (the carriageway: asphalt, and in a town the paved gutter along each kerb)
  const auto carriageway = [&] {
    const std::array<double, 2> a = reachOf(*rr->made(), p.edge(mid), GM_ASPHALT), g = reachOf(*rr->made(), p.edge(mid), GM_SETT);
    return std::array<double, 2>{std::max(a[0], g[0]), std::max(a[1], g[1])};
  };
  std::array<double, 2> asphalt = carriageway();
  CHECK(std::abs(asphalt[0] - (w + 2) / 2) < 0.05 && std::abs(asphalt[1] - (w + 2) / 2) < 0.05, "its carriageway reaches %.2f m and %.2f m from the middle (%.2f)", asphalt[0], asphalt[1], (w + 2) / 2);
  std::array<double, 2> pavement = reachOf(*rr->made(), p.edge(mid), GM_SIDEWALK);
  CHECK(std::abs(pavement[0] - ((w + 2) / 2 + walk)) < 0.05 && std::abs(pavement[1] - ((w + 2) / 2 + walk)) < 0.05, "its pavements lie beyond: %.2f m, %.2f m", pavement[0], pavement[1]);
  // the footprint of what the tiles' own meshes hold of it: the street as it was, not the fields beside it
  {
    PolySample s;
    samplePolyline(p.edge(mid).pl, p.edge(mid).len / 2, s);
    CHECK(rr->masked(s.x, s.z) && rr->masked(s.x + s.tz * (w / 2 + 1), s.z - s.tx * (w / 2 + 1)), "the street's place is masked");
    CHECK(!rr->masked(s.x + s.tz * 30, s.z - s.tx * 30) && !rr->masked(1150, 1250), "the middle of the block is not");
  }
  // the left pavement taken away
  CHECK(p.change("sl", Json(0)), "no pavement on the left");
  pavement = reachOf(*rr->made(), p.edge(mid), GM_SIDEWALK);
  CHECK(pavement[0] == 0 && pavement[1] > (w + 2) / 2 + 1, "the left pavement is gone, the right one is there (%.2f, %.2f)", pavement[0], pavement[1]);
  CHECK(reachOf(*rr->made(), p.edge(mid), GM_VERGE)[0] > (w + 2) / 2 + 1, "a verge lies there now");
  // a lane more: more paint (the town's streets are marked where the map says so – here by the flag)
  const size_t paint = paintOf(*rr->made());
  p.change("f&64", Json(1));
  const size_t marked = paintOf(*rr->made());
  CHECK(p.change("lf", Json(2)), "a second lane");
  CHECK(paintOf(*rr->made()) > marked && marked >= paint, "more paint with a lane more (%zu, %zu, %zu)", paint, marked, paintOf(*rr->made()));
  // undone: the picture of the street as the map has it (made anew all the same: the tiles' triangles stay masked)
  while (p.ed->undo()) p.settle();
  p.settle();
  asphalt = carriageway();
  pavement = reachOf(*rr->made(), p.edge(mid), GM_SIDEWALK);
  CHECK(std::abs(asphalt[0] - w / 2) < 0.05 && std::abs(pavement[0] - (w / 2 + walk)) < 0.05, "undone: as wide as it was, with its pavement (%.2f, %.2f)", asphalt[0], pavement[0]);
}

// --- the screen ----------------------------------------------------------------------------------------

void theScreen() {
  Place p;
  const dom::El ui = dom::el("div");
  const dom::El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 450});
  ShellHost h;
  h.ui = ui;
  h.canvas = canvas;
  const std::shared_ptr<Camera> camera = perspectiveCamera(50, 16.0 / 9, 0.5, 4000);
  h.camera = camera;
  h.editor = p.ed.get();
  h.lang = [] { return std::string("en"); };
  h.heightAt = [](double, double) { return 100.0; };
  Shell shell(std::move(h));
  shell.open(1150, 100, 1100);
  const int mid = p.street(1, 1, 2, 1);
  p.select(mid);
  const auto row = [&](const char* key) { return shell.inspector.querySelector(std::string(".ed-row[data-key=\"") + key + "\"]"); };
  for (const char* key : {"n", "r", "mf", "mb", "z", "dir", "lf", "lb", "w", "sl", "sr", "ac", "closed", "no&2", "no&4", "no&8", "no&16", "no&32", "f&256", "f&16"}) CHECK(static_cast<bool>(row(key)), "the inspector has a row for %s", key);
  CHECK(shell.manyBtn && shell.manyBtn.getAttribute("aria-label") == "Select several" && shell.manyBtn.getAttribute("aria-pressed") == "false", "the bar has the button for several");
  shell.manyBtn.click();
  CHECK(p.ed->adding && shell.manyBtn.getAttribute("aria-pressed") == "true" && !shell.hint.hidden(), "pressed: taps add, and the hint says so");
  shell.manyBtn.click();
  // "Whole street", then the zone by its button
  const dom::El more = shell.inspector.querySelector(".ed-road-more");
  CHECK(more && more.querySelectorAll(".ed-btn").size() == 2, "the two buttons for the roads that belong to it");
  more.querySelectorAll(".ed-btn")[1].click();
  CHECK(p.ed->selectedCount() == 3 && shell.inspector.querySelector(".ed-many").textContent() == "Selected: 3", "three selected: %s", shell.inspector.querySelector(".ed-many").textContent().c_str());
  // (the second choice of the zone's row: 30)
  row("z").querySelectorAll(".ed-choice")[1].click();
  p.settle();
  for (int id : {p.street(0, 1, 1, 1), mid, p.street(2, 1, 3, 1)}) CHECK(p.edge(id).zone == 30, "road %d: zone 30 by the button", id);
  CHECK(row("mf").querySelector("output").textContent() == "30 km/h", "the limit's row shows it: %s", row("mf").querySelector("output").textContent().c_str());
  // one way by its button; the lanes' row follows
  p.select(mid);
  row("dir").querySelectorAll(".ed-choice")[1].click();
  p.settle();
  CHECK(p.edge(mid).lanesB == 0 && row("lb").querySelector("output").textContent() == "0", "one way by the button");
  // closed by its tick
  row("closed").querySelector(".ed-choice").click();
  p.settle();
  CHECK((p.edge(mid).no & NO_ALL) != 0 && row("closed").querySelector(".ed-choice").textContent() == "☑", "closed by the tick");
  // mixed
  shell.inspector.querySelector(".ed-road-more").querySelectorAll(".ed-btn")[1].click();
  CHECK(p.ed->selectedCount() == 3 && row("closed").querySelector(".ed-choice").textContent() == "◪" && row("lb").querySelector("output").textContent() == "mixed", "what differs says so: %s",
        row("lb").querySelector("output").textContent().c_str());
  // the mark is an arrow along the road
  shell.frame(*camera);
  CHECK(shell.mark.hasClass("ed-arrow") || shell.mark.hidden(), "a road's mark is an arrow");
  shell.close();
  ui.remove();
  canvas.remove();
}

void texts() {
  for (const Property& prop : propertiesOf("edge")) {
    CHECK(text(prop.label, "en") != prop.label, "a text for %s", prop.label.c_str());
    for (const PropOption& o : prop.options)
      if (!o.plain) CHECK(text(o.label, "en") != o.label, "a text for %s", o.label.c_str());
  }
  for (const char* key : {"ed.selectMore", "ed.hint.more", "ed.selected", "ed.mixed", "ed.step.setMany", "ed.road.toJunctions", "ed.road.street", "ed.road.arrow"})
    CHECK(text(key, "en") != key, "a text for %s", key);
}

}  // namespace

int main() {
  plat::localStorage().removeItem(SESSION_KEY);
  whatAChangeSets();
  texts();
  bitKeys();
  plat::localStorage().removeItem(SESSION_KEY);
  severalRoads();
  plat::localStorage().removeItem(SESSION_KEY);
  theWorldFollows();
  plat::localStorage().removeItem(SESSION_KEY);
  peopleFollow();
  plat::localStorage().removeItem(SESSION_KEY);
  thePicture();
  plat::localStorage().removeItem(SESSION_KEY);
  theScreen();
  plat::localStorage().removeItem(SESSION_KEY);
  if (failures) {
    std::printf("road_rules_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("road_rules_test: ok");
  return 0;
}
