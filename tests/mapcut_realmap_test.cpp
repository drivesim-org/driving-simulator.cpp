// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (the world editor, G3): the real map cut into two pieces and put together again (patch/mapcut.h, tools/dev/maptool;
 * docs/MAPCUT.md) – the pieces west and east of x = 0 through Kassel's western quarters (6 × 3 km each), as
 * `maptool segment --box` makes them, then `maptool combine` of both:
 *
 *  - every road over the seam is cut on both sides and stitched again (none left as an end of the map along the seam);
 *  - the planner's network of the combined map plans from the west piece into the east one as the map's own does;
 *  - the combined map as the game opens it: its lanes lead over the seam, a car driven by the autopilot crosses it on a
 *    street of the town, and the traffic's cars drive from one piece into the other;
 *  - the tiles, places, stops and lines of each piece.
 *
 * Runs in CI's "Real map" job (docs/REALMAP-CI.md); without the map it says so and passes.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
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
#include "tests/game_realmap.h"
#include "world/lanes.h"
#include "world/loader.h"
#include "world/mapfiles.h"
#include "world/mappart.h"
#include "world/netfile.h"
#include "world/routegraph.h"
#include "world/worldjson.h"

using namespace fs;

namespace {

int failures = 0;
#define CHECK(cond, ...)        \
  do {                          \
    if (!(cond)) {              \
      std::printf("FAIL ");     \
      std::printf(__VA_ARGS__); \
      std::printf("\n");        \
      failures++;               \
    } else {                    \
      std::printf("ok   ");     \
      std::printf(__VA_ARGS__); \
      std::printf("\n");        \
    }                           \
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

std::shared_ptr<Mem> filesOf(const patch::MapCutResult& r) {
  auto m = std::make_shared<Mem>();
  m->files = r.files;
  return m;
}

patch::MapCutResult work(std::vector<patch::MapInput> in, const patch::MapPlan& plan) {
  patch::MapCutResult r = plat::native::wait(patch::cutMaps(std::move(in), plan));
  if (!r.ok) std::printf("  (the work failed: %s)\n", r.error.c_str());
  for (const std::string& n : r.notes) std::printf("  note: %s\n", n.c_str());
  std::printf("  %d junctions, %d roads, %d cut, %d stitched, %d ends, %d tiles, %d chunks\n", r.nodes, r.edges, r.cut, r.stitched, r.ends, r.tiles, r.chunks);
  return r;
}

patch::MapPlan box(double x0, double z0, double x1, double z1) {
  patch::MapPlan p;
  p.op = "segment";
  p.inputs = {""};
  p.box = std::array<double, 4>{x0, z0, x1, z1};
  return p;
}

NetData netOf(const patch::MapCutResult& r) { return unpackNet(plat::gunzip(r.files.at("net.bin.gz"))); }

struct Opened {
  std::shared_ptr<MapLoader> map;
  std::unique_ptr<LaneGraph> lanes;
};
Opened open(std::shared_ptr<MapFiles> files) {
  Opened o;
  o.map = plat::native::wait(MapLoader::open(std::move(files)));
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

/** the ground: the roads as the world has them, the land below at the height of a place near by */
class Level : public TerrainSource {
 public:
  double h = 0;
  double heightAt(double, double) override { return h; }
  int coverAt(double, double) override { return 0; }
};

}  // namespace

int main() {
  const std::string dir = realMapDir();
  if (dir.empty()) {
    std::printf("SKIP: no map\n");
    return 0;
  }
  std::shared_ptr<MapLoader> real = plat::native::wait(MapLoader::open(diskFiles(dir)));
  const patch::MapInput map{real->files(), "Nordhessen"};
  const double Z0 = -7000, Z1 = -1000, W = 3000;

  std::printf("the west piece\n");
  const patch::MapCutResult west = work({map}, box(-W, Z0, 0, Z1));
  std::printf("the east piece\n");
  const patch::MapCutResult east = work({map}, box(0, Z0, W, Z1));
  CHECK(west.ok && east.ok, "both pieces cut");
  CHECK(west.tiles == 72 && east.tiles == 72, "72 tiles each (%d, %d)", west.tiles, east.tiles);
  CHECK(west.cut > 40 && east.cut > 40, "many roads cut where they leave a piece (%d, %d)", west.cut, east.cut);
  CHECK(west.index.places.size() > 3 && east.index.places.size() > 3, "places in both (%zu, %zu)", west.index.places.size(), east.index.places.size());
  CHECK(west.files.count("stops.json.gz") && west.files.count("buslines.json.gz") && west.files.count("far.bin.gz"), "stops, bus lines and the far view of the west piece");

  std::printf("both combined\n");
  patch::MapPlan both;
  both.op = "combine";
  both.inputs = {"west", "east"};
  both.name = "Kassel West";
  const patch::MapCutResult joined = work({patch::MapInput{filesOf(west), "west"}, patch::MapInput{filesOf(east), "east"}}, both);
  CHECK(joined.ok, "combined");
  CHECK(joined.tiles == 144 && joined.nodes > 1000, "all 144 tiles, %d junctions", joined.nodes);
  // the seam: every end of a piece on x = 0 (away from the corners) found its other half
  int seamEnds = 0, seamStitched = 0;
  for (const auto& s : joined.stitches)
    if (std::fabs(s[0]) < 0.2) seamStitched++;
  {
    std::map<int, NodeJson> nodes;
    for (const auto& [path, bytes] : joined.files) {
      if (!path.starts_with("w/")) continue;
      WorldChunkJson c;
      if (!jsonParse(jsonTextOf(plat::gunzip(bytes)), c)) continue;
      for (auto& [id, n] : c.nodes) nodes[id] = n;
    }
    for (const auto& [id, n] : nodes)
      if (n.t == CTRL_MAP_END && std::fabs(n.x) < 0.2 && n.z > Z0 + 50 && n.z < Z1 - 50) {
        seamEnds++;
        std::printf("  an end left on the seam: junction %d at (%.2f, %.2f)\n", id, n.x, n.z);
      }
  }
  CHECK(seamStitched > 20, "the roads over the seam stitched (%d)", seamStitched);
  CHECK(seamEnds <= std::max(1, seamStitched / 50), "no end of the map left on the seam (%d)", seamEnds);
  CHECK(joined.stitched == seamStitched, "stitched on the seam only (%d of %d)", seamStitched, joined.stitched);

  // ---- the planner's network: from the west piece into the east one, as on the map's own network
  const NetData d = netOf(joined);
  const RouteGraph g = routeGraphOfNet(d);
  const std::vector<uint8_t> mainNet = mainWays(g);
  std::vector<int> starts, goals;
  for (size_t w = 0; w < static_cast<size_t>(g.n); w++) {
    if (!mainNet[w] || g.len[w] < 50 || (g.kind[w] & (RG_NO_ENTRY | RG_MINOR))) continue;
    if (g.x0[w] > -2000 && g.x0[w] < -1200 && g.z0[w] > -5000 && g.z0[w] < -3000) starts.push_back(static_cast<int>(w));
    if (g.x0[w] > 1200 && g.x0[w] < 2000 && g.z0[w] > -5000 && g.z0[w] < -3000) goals.push_back(static_cast<int>(w));
  }
  int found = 0, tried = 0;
  std::vector<std::pair<int, int>> pairs;
  for (size_t k = 0; k < 10 && k < starts.size() && k < goals.size(); k++) {
    const int s = starts[k * starts.size() / 10], t = goals[k * goals.size() / 10];
    tried++;
    const std::optional<std::vector<int>> route = quickest(g, s, t);
    if (!route) continue;
    found++;
    pairs.emplace_back(s, t);
  }
  CHECK(tried >= 3 && found == tried, "the planner goes from the west piece into the east one (%d of %d)", found, tried);
  {
    // the same trip on the map's own network: as long, give or take the bits cut off at the pieces' outer edges
    const std::shared_ptr<const NetData> own = plat::native::wait(real->net());
    if (own && !pairs.empty()) {
      const RouteGraph og = routeGraphOfNet(*own);
      const auto wayNear = [&](const RouteGraph& gr, float x0, float z0, float x1, float z1) {
        for (int w = 0; w < gr.n; w++)
          if (std::fabs(gr.x0[static_cast<size_t>(w)] - x0) < 0.5 && std::fabs(gr.z0[static_cast<size_t>(w)] - z0) < 0.5 && std::fabs(gr.x1[static_cast<size_t>(w)] - x1) < 0.5 &&
              std::fabs(gr.z1[static_cast<size_t>(w)] - z1) < 0.5)
            return w;
        return -1;
      };
      const auto [s, t] = pairs[0];
      const int os = wayNear(og, g.x0[static_cast<size_t>(s)], g.z0[static_cast<size_t>(s)], g.x1[static_cast<size_t>(s)], g.z1[static_cast<size_t>(s)]);
      const int ot = wayNear(og, g.x0[static_cast<size_t>(t)], g.z0[static_cast<size_t>(t)], g.x1[static_cast<size_t>(t)], g.z1[static_cast<size_t>(t)]);
      const std::optional<TimedRoute> a = quickestTimed(g, s, t);
      const std::optional<TimedRoute> b = os >= 0 && ot >= 0 ? quickestTimed(og, os, ot) : std::nullopt;
      CHECK(a && b && a->secs < b->secs * 1.3 + 30 && a->secs > b->secs * 0.7 - 30, "a trip takes as long as on the map's own network (%.0f s, %.0f s)", a ? a->secs : -1, b ? b->secs : -1);
    }
  }

  // ---- the combined map as the game opens it
  Opened o = open(filesOf(joined));
  World& world = o.map->world;
  CHECK(static_cast<int>(world.allEdges.size()) == joined.edges, "every road loaded (%zu of %d)", world.allEdges.size(), joined.edges);
  {
    const RouteGraph lg = routeGraphOf(*o.lanes);
    int lanesFound = 0;
    for (const auto& [s, t] : pairs)
      if (quickest(lg, s, t)) lanesFound++;
    CHECK(!pairs.empty() && lanesFound == static_cast<int>(pairs.size()), "the lanes lead from the west piece into the east one (%d of %zu)", lanesFound, pairs.size());
  }
  // a stitched street of the town, two ways, long enough on both sides: the autopilot drives over it
  Node* seam = nullptr;
  Lane* in = nullptr;
  for (const Node* n : world.allNodes) {
    if (std::fabs(n->x) > 0.2 || n->arms.size() != 2 || n->ctrl != CTRL_NONE) continue;
    const Edge* e0 = n->arms[0]->edge;
    const Edge* e1 = n->arms[1]->edge;
    if (!e0 || !e1 || e0->lanesF < 1 || e0->lanesB < 1 || e1->lanesF < 1 || e1->lanesB < 1 || e0->len < 60 || e1->len < 60) continue;
    if (e0->cls > SECONDARY && e0->cls != TERTIARY && e0->cls != RESIDENTIAL) continue;
    const LaneGraph::EdgeLanes* el = o.lanes->edgeLanes[e0->id];
    if (!el) continue;
    for (Lane* l : el->fwd)
      if (l->to == n && l->idx == 0) in = l;
    for (Lane* l : el->back)
      if (l->to == n && l->idx == 0) in = l;
    if (in && !in->out.empty()) {
      seam = const_cast<Node*>(n);
      break;
    }
    in = nullptr;
  }
  CHECK(seam && in, "a street over the seam to drive (%s)", seam ? "found" : "none");
  if (seam && in) {
    SignalSystem signals(world.signals);
    Traffic traffic(world, *o.lanes, signals);
    traffic.targetCount = 0;
    RuleMonitor rules(world, *o.lanes, signals, traffic);
    Level terrain;
    terrain.h = seam->y - 0.5;
    WorldGround ground(world, terrain);
    Vehicle v(COMPACT_CAR_AUTOMATIC, ground);
    PolySample at;
    lanePoint(*in, std::max(0.0, in->len - 35), at);
    v.teleport(at.x, at.y + 0.05, at.z, std::atan2(-at.tx, -at.tz));
    v.resetDrivetrain(true);
    AutoDriverOptions opts;
    opts.spec = COMPACT_CAR_AUTOMATIC;
    opts.front = 2.2;
    AutoDriver driver(world, signals, rules, &traffic, opts);
    const double side0 = at.x < 0 ? -1 : 1;
    double mpos[3] = {at.x, at.y, at.z};
    const std::vector<Connector*> noRoute;
    double past = 0;
    for (double t = 0; t < 60 && past < 25; t += 1.0 / 120) {
      const AutoCommand& cmd = driver.step(1.0 / 120, v, mpos, noRoute);
      v.step(1.0 / 120, DriverInput{.steer = cmd.steer, .throttle = cmd.throttle, .brake = cmd.brake, .clutch = 0, .handbrake = 0, .gear = 1, .ignition = true, .starter = false});
      v.getModelPosition(mpos);
      if ((mpos[0] < 0 ? -1 : 1) != side0) past = std::hypot(mpos[0] - seam->x, mpos[2] - seam->z);
    }
    std::printf("  the seam at (%.1f, %.1f); the car from (%.1f, %.1f) to (%.1f, %.1f)\n", seam->x, seam->z, at.x, at.z, mpos[0], mpos[2]);
    CHECK(past >= 25, "the autopilot drove over the seam and on (%.0f m past it)", past);

    // the traffic round the seam: cars from one piece into the other
    traffic.targetCount = 40;
    traffic.spawnRadius = 1200;
    const PlayerState player{.x = seam->x, .y = seam->y + 60, .z = seam->z, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
    std::map<int64_t, int> sideOf;
    int over = 0;
    for (int step = 0; step < 30 * 900 && over < 5; step++) {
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
    CHECK(over >= 5, "the traffic's cars drive from one piece into the other (%d times)", over);
  }
  std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
  return failures ? 1 : 0;
}
