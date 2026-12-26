// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/world.ts @ v1.7.7
/**
 * Runtime road network (`World`): linked `Node` / `Edge` / `Arm` topology, junction
 * polygon geometry, dual 40 m spatial indices (`SegGrid` + `Grid2<Node*>`), and the
 * analytic multi-level road-surface function (`edgeY`, `planeY`, `surfaceAt`, `locate`,
 * `nearestRoad`).
 *
 * Pipeline role & callers (85 source files + 43 tests):
 * - Single source of truth shared between offline map baking / editor regeneration
 *   (`worldgen/roadmesh.h`, `worldgen/streetpaint.h`, `worldgen/median.h`, `worldgen/parking.h`,
 *   `worldgen/roadside.h`, `worldgen/tunnel.h`, `editor/bake.cpp`) and runtime gameplay/physics
 *   (`sim/ground.h`, `sim/traffic.h`, `sim/rules.h`, `sim/autodriver.h`, `sim/signals.h`,
 *   `sim/pedestrians.h`, `sim/cyclists.h`, `game/nav.h`, `world/lanes.cpp`, `world/routegraph.cpp`).
 *   Using the exact same `edgeY`/`planeY` and junction polygon math guarantees tyre contact
 *   matches rendered asphalt to the millimetre.
 *
 * Ownership & pointer-stability invariants:
 * - `World` owns all live junctions (`Sparse<Node> nodes`) and roads (`Sparse<Edge> edges`);
 *   each object keeps a fixed heap address for its entire lifetime in the world.
 * - Both `Arm` endpoints are embedded inside `Edge::ends[2]` (`armA`, `armB`) and live as long
 *   as their owning `Edge`; `Node::arms` holds non-owning pointers to them in CCW order.
 * - Streaming eviction (`remove()`) and two-phase editor edits (`replaceBegin()`/`replaceEnd()`)
 *   move evicted objects into `goneEdges_`/`goneNodes_` until the *next* removal call, keeping
 *   pointers dereferenceable while downstream observers (`LaneGraph`, traffic, rules) detach.
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/geom.h"
#include "world/narrowing.h"
#include "spatial/seggrid.h"
#include "spatial/sparse.h"
#include "world/types.h"
#include "world/xsection.h"

namespace fs {

struct Node;
struct Edge;

/**
 * Half-edge attachment connecting one end of an `Edge` (`armA` if `out == true`, `armB` if false)
 * to a `Node`. Owned inline inside `Edge::ends[2]` and referenced in CCW order by `Node::arms`.
 *
 * Carries junction-approach metadata (priority `role`, active signal group `sg` vs physical
 * head `lamp`, per-turn arrow signals `turnSg[4]`/`turnLamp[4]`, `stopS`, `cut`) and cached
 * outward geometry (`dx, dz, ang`, carriageway `half`-width, sidewalk widths `swL`/`swR`
 * viewed looking away from `node`).
 */
struct Arm {
  Node* node = nullptr;
  Edge* edge = nullptr;
  /** true when the edge leaves the node (node === edge.a) */
  bool out = false;
  /** index in node.arms (counter-clockwise order) */
  int idx = 0;
  int role = ROLE_NONE;
  /** the group of the signal controller that rules this approach – -1: none, or its lights are out of order */
  int sg = -1;
  /** the group of the light that stands at this approach (it stands there when it is out of order, too); -1: none */
  int lamp = -1;
  // --- 2.4 (N5, the world editor): separate arrow signals per turn (ArmJson.tg) ---
  /** the group of the arrow signal for each turn from this approach (index TURN: straight, left, right, U-turn), -1: the arm's own; `turnLamp` the lights that stand there, `turnSg` those that rule (-1 while the lights are out) */
  int turnLamp[4] = {-1, -1, -1, -1};
  int turnSg[4] = {-1, -1, -1, -1};
  /** the group that rules who takes turn `turn` (TURN) from here: its arrow signal's, else the approach's own (-1: none) */
  int groupFor(int turn) const { return turn >= 0 && turn < 4 && turnSg[turn] >= 0 ? turnSg[turn] : sg; }
  /** … and the light that stands for it */
  int lampFor(int turn) const { return turn >= 0 && turn < 4 && turnLamp[turn] >= 0 ? turnLamp[turn] : lamp; }
  /** has the approach an arrow signal of its own for a turn? */
  bool turnLamps() const { return turnLamp[0] >= 0 || turnLamp[1] >= 0 || turnLamp[2] >= 0 || turnLamp[3] >= 0; }
  // --- 2.4 (N5): end ---
  /** stop/yield line distance from the node */
  double stopS = 0;
  /** 2.2: … as the junction's record says it (ArmJson.sl – a mapped line, light or crossing; 0: none): `stopS` is this or the cut, whichever is further */
  double stopRec = 0;
  double cut = 0;
  /** unit direction pointing away from the node */
  double dx = 1;
  double dz = 0;
  double ang = 0;
  double half = 0;
  /** sidewalk widths left/right when looking away from the node */
  double swL = 0;
  double swR = 0;
  /** true if vehicles can arrive at the node on this arm */
  bool isApproach = false;
  /** true if vehicles can leave the node on this arm */
  bool isExit = false;
};

/** 2.4 (N5): an approach as its junction's record writes it (ArmJson: road, role, group, stop line, the groups of its arrow signals per turn) */
ArmJson armRecord(const Arm& a);

/**
 * Live road edge spanning `a -> b` along a 3D centreline `Polyline3 pl`.
 *
 * Geometric invariants:
 * - `cutA`/`cutB` trim the carriageway ribbon back from `a`/`b` so junction polygons
 *   (`Node::shape`) replace the overlap zone; `blendA`/`blendB = min(14 m, 0.45 * usable)`
 *   relax `edgeY()` smoothly from each tilted junction plane onto the edge polyline profile.
 * - `xings` stores crossing records in-place for the edge's lifetime so `World::crossings`
 *   raw pointers stay valid until `takeEdge()`/`remove()`.
 * - Non-copyable because `armA`/`armB` point to embedded `ends[0]`/`ends[1]`.
 */
struct Edge {
  int id = 0;
  Node* a = nullptr;
  Node* b = nullptr;
  int cls = 0;
  double tier = 0;
  std::string name;
  std::string ref;
  Polyline3 pl;
  double len = 0;
  int lanesF = 0;
  int lanesB = 0;
  double laneW = 0;
  double width = 0;
  /** paved strip outside the lanes on each side */
  double margin = 0;
  /** what lies between the outermost lane and the kerb on the left / right of a→b: the hard strip, a cycle lane, parked cars (src/world/xsection.h) */
  double marginL = 0;
  double marginR = 0;
  /** the cross-section beyond the lanes, left and right of a→b (src/world/xsection.h); null: nothing said */
  std::shared_ptr<const RoadSideJson> xl;
  std::shared_ptr<const RoadSideJson> xr;
  /** a carriageway of a dual road: what lies on its left (MEDIAN bits) */
  int median = 0;
  /** height of the kerb on the left / right */
  double kerbL = 0;
  double kerbR = 0;
  double maxF = 0;
  double maxB = 0;
  int zone = 0;
  int surf = SURF_ASPHALT;
  double swL = 0;
  double swR = 0;
  int flags = 0;
  int access = 0;
  /** 2.2 (editor): who may not use it (NoUse bits, EdgeJson.no) */
  int no = 0;
  /** 2.4 (lane u): its bus lanes (BusLaneBits, EdgeJson.bl) – `busLaneOf` says whether a direction has one */
  int busLanes = 0;
  /** 2.2 (editor): how many times as likely as elsewhere it has road works on a day (EdgeJson.rw: 0 never, 1000 and more always) */
  double works = 1;
  /** 2.2 (worldgen): the give-way line as the road's record says (EdgeJson.gl) – the map's mesher reads it from the record */
  std::optional<int> giveWayLine;
  // --- 2.2 (worldgen/streetpaint): what the road's record says of the paint the map's mesher reads from the record ---
  /** zigzag lines along the kerbs: all along (EdgeJson.zz, bits) and over stretches (EdgeJson.zs) */
  int zigzag = 0;
  std::vector<double> zigzagRuns;
  /** text painted in the lanes (EdgeJson.rt) */
  std::vector<std::tuple<std::string, double, int>> roadTexts;
  // --- 2.2: end ---
  double cutA = 0;
  double cutB = 0;
  int layer = 0;
  std::string turnF;
  std::string turnB;
  int64_t osm = 0;
  /** traffic calming across the carriageway (EdgeJson.cm; src/world/roadfeatures.h), null: none */
  std::optional<std::vector<double>> calm;
  /** kerb build-outs narrowing the carriageway (EdgeJson.bo; src/world/narrowing.h), null: none */
  std::optional<std::vector<Narrowing>> narrow;
  /** 1: meets other roads over a continuous pavement (EdgeJson.mk) */
  int mouth = 0;
  Arm* armA = nullptr;
  Arm* armB = nullptr;
  /** blend lengths over which the surface relaxes from junction plane to profile */
  double blendA = 0;
  double blendB = 0;
  double minX = 0;
  double maxX = 0;
  double minZ = 0;
  double maxZ = 0;
  /** the crossings on this edge (they keep their place for as long as the road lives: `World::crossings` points to them) */
  std::vector<CrossingJson> xings;

  /** the two arms themselves, at a and at b – `armA` and `armB` point here once the world has made the road */
  Arm ends[2];

  Edge() = default;
  Edge(const Edge&) = delete;
  Edge& operator=(const Edge&) = delete;
};

/** One kerb line between two neighbouring arms of a junction. */
struct JunctionCorner {
  /** flat [x,z,…] from the left mouth of arm i to the right mouth of arm i+1 */
  std::vector<double> kerb;
  /** sidewalk width at the start (arm i, its left side) and end (arm i+1, right side) */
  double swA = 0;
  double swB = 0;
  /** index range of the fillet arc inside `kerb` (point indices), -1 when none */
  int arc0 = -1;
  int arc1 = -1;
  double ox = 0;
  double oz = 0;
  double r = 0;
};

struct JunctionShape {
  /** counter-clockwise flat ring [x,z,…] of the carriageway area */
  std::vector<double> ring;
  std::vector<JunctionCorner> corners;
  double minX = 0;
  double maxX = 0;
  double minZ = 0;
  double maxZ = 0;
};

/**
 * Live junction or road-endpoint vertex in the runtime road network.
 *
 * Lifecycle states:
 * - **Stub (`stub == true`)**: created lazily when a loaded edge's far endpoint lies in an
 *   unloaded 4 km chunk (or temporarily during `replaceBegin()`..`replaceEnd()`). Holds no
 *   `JunctionShape` and does not route traffic across it.
 * - **Complete (`stub == false`)**: populated from `NodeJson` by `completeNode()`, with CCW
 *   `arms`, `JunctionShape` indexed in `nodeGrid_`, and optional dark-signal fallback (`dark`).
 */
struct Node {
  int id = 0;
  double x = 0;
  double y = 0;
  double z = 0;
  double gx = 0;
  double gz = 0;
  int ctrl = CTRL_NONE;
  std::vector<Arm*> arms;
  /** its signal controller, or -1 */
  int sc = -1;
  /**
   * The traffic lights of this junction are out of order: they flash amber.
   * It is ruled by its signs then – or by right before left –, and `ctrl`
   * says so; the heads still stand there (`Arm.lamp`).
   */
  bool dark = false;
  std::vector<double> fr;
  double tc = 0;
  int64_t osm = 0;
  std::unique_ptr<JunctionShape> shape;
  /**
   * Only the roads that are loaded are known of this junction – its own
   * piece of the map is not (the network comes in chunks).  It has no area
   * and nothing leads through it yet; it is where the loaded network ends.
   */
  bool stub = false;
};

/** What changed when a piece of the network was added or taken away. */
struct WorldChange {
  /** roads that came (or went) */
  std::vector<Edge*> edges;
  /** junctions that are whole now (or no longer) */
  std::vector<Node*> nodes;
};

struct SurfaceHit {
  /** surface height */
  double y = 0;
  /** edge the point belongs to (nearest centreline), or null when off-road */
  Edge* edge = nullptr;
  /** node whose junction area contains the point, or null */
  Node* node = nullptr;
  /** station along the edge (from node a) and signed lateral offset (+ = left of a→b) */
  double s = 0;
  double off = 0;
  /** 0 = carriageway, 1 = sidewalk, 2 = off-road */
  int zone = 2;
  int surf = SURF_GRASS;
};

inline SurfaceHit newSurfaceHit() { return SurfaceHit(); }

/** Point on an arm at distance `d` from its node. */
PolySample& armPoint(const Arm& arm, double d, PolySample& out);

/**
 * Pipeline step: decide how far each arm is cut back from the node and which
 * kerb radius each corner gets.  Writes `arm.cut`, `edge.cutA/B`, `node.fr`.
 */
void computeJunctionCuts(Node& node);

/** Build the carriageway polygon and kerb lines of a junction from stored cuts/radii. */
std::unique_ptr<JunctionShape> buildJunctionShape(const Node& node);

/** The centre line of an edge from its packed form (EdgeJson.q): metres. */
std::vector<double> edgePoints(const std::vector<double>& q);

/** … and into it. */
std::vector<double> packEdgePoints(const std::vector<double>& p);

struct WorldOptions {
  /** the signal controllers (by their number) whose lights are out of order */
  std::function<bool(int controller)> lightsOut;
};

class World {
 public:
  /** what was read first: the description of the map (and, for a map in one piece, all of it) */
  WorldJson json;
  const WorldMetaJson& meta;
  /** by their number in the whole map – with gaps where the map is not loaded: go through `allNodes` / `allEdges` */
  Sparse<Node> nodes;
  Sparse<Edge> edges;
  /** every junction (stubs too) and every road that is loaded */
  OrderedSet<Node> allNodes;
  OrderedSet<Edge> allEdges;
  /** signal controllers by their number (with gaps, like the nodes) */
  Sparse<SignalControllerJson> signals;
  /** the crossings of all loaded roads */
  std::vector<CrossingJson*> crossings;

  /**
   * How many times a piece was taken out of the world (`remove`).  Who keeps things for the
   * roads and junctions that went lets go of them for good when the next piece goes.
   */
  uint64_t removals = 0;

  /**
   * Which signal controllers are out of order (their lights flash amber):
   * asked when a junction is put together.  See `Node.dark`.
   */
  std::function<bool(int controller)> lightsOut;

  /**
   * A map in one piece (all its nodes and edges in `json`) – or, with none
   * in it, an empty one that pieces are added to (`add`).
   */
  explicit World(WorldJson json, WorldOptions opts = {});
  World(const World&) = delete;
  World& operator=(const World&) = delete;

  /**
   * Add a piece of the network: the junctions of a chunk and every road at
   * them.  Roads that are there already (they came with the chunk beside)
   * are kept; junctions known only as the far end of such a road become
   * whole.  Returns the new roads and the junctions that are whole now –
   * for whoever keeps something for each of them (the lanes, the signals).
   */
  WorldChange add(const WorldChunkJson& chunk);

  /**
   * Take a piece of the network away again: these junctions (those of a
   * chunk).  A road goes when the junctions at both its ends are gone; a
   * junction with a road that stays is kept as the end of that road.
   * Returns what went – to be told to whoever keeps something for it,
   * BEFORE this is called if they need to look at it once more.
   *
   * (What went can still be looked at – it is given back to the memory only
   * when `remove` is called the next time.)
   */
  WorldChange remove(const std::vector<int>& nodeIds);

  /**
   * 2.2 (the world editor, docs/EDITOR.md 6.2): change roads and junctions that are loaded – in two steps, so
   * that whoever keeps something for them is told as when a piece of the map goes and another comes.
   *
   * `replaceBegin(put, drop)` takes out every road of `put` that is there and every road of `drop`, and makes
   * the junctions concerned – those of `put`, and those at the ends of these roads – ends of roads again
   * (stubs, without an area).  It returns what went, as `remove` does (and keeps it valid as long).
   * `replaceEnd()` then puts in the roads and signal controllers of `put` and makes the junctions whole again:
   * from their records in `put`, and those `put` does not hold from what the world knew of them (without the
   * roads that were dropped).  It returns what came, as `add` does.
   *
   * A road of `put` that is new, a junction that is new: added.  A junction that was only the end of a road
   * (its piece of the map is not loaded) stays that unless `put` holds its record.
   */
  WorldChange replaceBegin(const WorldChunkJson& put, const std::vector<int>& dropEdges = {});
  WorldChange replaceEnd();
  /** 2.2: what the world knows of a junction that is whole, as the record it was made from (its arms, their roles, lights and stop lines) */
  NodeJson nodeRecord(const Node& node) const;

  bool isBanned(const Edge& from, const Node& via, const Edge& to) const { return isBanned(from.id, via.id, to.id); }
  /** the same by their numbers */
  bool isBanned(int from, int via, int to) const;

  /**
   * Evaluate the tilted junction plane height (metres ASL) of `node` at `(x, z)`:
   * `node.y + node.gx * (x - node.x) + node.gz * (z - node.z)`.
   */
  double planeY(const Node& node, double x, double z) const { return node.y + node.gx * (x - node.x) + node.gz * (z - node.z); }

  /**
   * Analytic road surface elevation on `edge` at station `s` and ground position `(x, z)`.
   *
   * Evaluates `samplePolyline(edge.pl, s).y` and smoothly blends toward `planeY(*edge.a, x, z)`
   * within `blendA` metres of `cutA` (and toward `planeY(*edge.b, x, z)` within `blendB` metres
   * of `len - cutB`) via cubic `1 - smoothstep(0, blend, distFromCut)`. Shared identically by
   * physics (`surfaceAt`) and `worldgen/roadmesh.cpp`.
   */
  double edgeY(const Edge& edge, double s, double x, double z) const;

  /**
   * Query the exact drivable or walkable road surface beneath `(x, z)` for physics and AI.
   *
   * Multi-level deck & tie-breaking rules:
   * - Any surface higher than `ceiling = yRef + 1.6 m` is ignored so vehicles driving under
   *   a bridge or inside a tunnel never snap up onto the overhead deck.
   * - Evaluates three passes: (1) junction carriageway polygons (`nodeGrid_`, score `-50`),
   *   (2) edge carriageways & sidewalks (`segGrid_` with inline AABB pre-filter, calm lift,
   *   and lowered driveway kerb ramps), and (3) junction corner sidewalks (`pointNearKerb`,
   *   score `3`, skipped if carriageway already hit).
   * - Among candidates, `consider()` picks the higher deck when separated by `> 1.5 m`, or
   *   the lowest lateral score on the same deck. Returns `false` (`out.zone = 2`) when off-road.
   */
  bool surfaceAt(double x, double z, double yRef, SurfaceHit& out);

  /**
   * Map-match a point to the road network: nearest edge by lateral distance
   * within `maxDist` metres of its carriageway edge, and at most `maxDy`
   * metres above or below `yRef`.  Returns false if none.
   *
   * `maxDy` defaults to 4.5 m – how far a road may lie above or below the
   * point and still be taken for the one it stands on.  Callers that must
   * not take a road on a bridge for the road under it (src/sim/rules.ts)
   * pass a smaller one.
   */
  bool locate(double x, double z, double yRef, double maxDist, SurfaceHit& out, double maxDy = 4.5);

  /**
   * Nearest road footprint (carriageway + sidewalks) to a ground point, used
   * to shape the terrain around roads.  `out.off` holds the distance OUTSIDE
   * the footprint (0 when inside), `out.y` the road surface height there.
   * Edges with any of the `skipFlags` are ignored.
   */
  bool nearestRoad(double x, double z, double maxDist, int skipFlags, SurfaceHit& out);

  /** Visit the junctions whose area touches the given box (each once): visit(Node&). */
  template <class Visit>
  void nodesInBox(double minX, double minZ, double maxX, double maxZ, Visit&& visit) const {
    std::vector<int> seen;
    nodeGrid_.queryBox(minX, minZ, maxX, maxZ, [&](Node* n) {
      for (int id : seen)
        if (id == n->id) return;
      seen.push_back(n->id);
      const JunctionShape& sh = *n->shape;
      if (sh.maxX < minX || sh.minX > maxX || sh.maxZ < minZ || sh.minZ > maxZ) return;
      visit(*n);
    });
  }

  /** Visit the pieces of centre line near the given box: visit(Edge&, index of the segment) – a piece may come more than once. */
  template <class Visit>
  void segmentsInBox(double minX, double minZ, double maxX, double maxZ, Visit&& visit) const {
    segGrid_.queryBox(minX, minZ, maxX, maxZ, [&](int64_t code) { visit(*edges[code / 4096], static_cast<int>(code % 4096)); });
  }

  /** Visit edges whose padded bounding box touches the given box: visit(Edge&). */
  template <class Visit>
  void edgesInBox(double minX, double minZ, double maxX, double maxZ, Visit&& visit) const {
    std::unordered_set<int64_t> seen;
    segGrid_.queryBox(minX, minZ, maxX, maxZ, [&](int64_t code) {
      const int64_t id = code / 4096;
      if (!seen.insert(id).second) return;
      visit(*edges[id]);
    });
  }

 private:
  /** (a test looks into the grids to ask them as the lookup before this one did: tests/groundlookup_test.cpp) */
  friend struct WorldInside;

  /** forbidden turns: from edge → [via node, to edge, …] (few edges have any) */
  std::unordered_map<int, std::vector<int>> banned_;
  /**
   * edge segments: value = edgeId * 4096 + segmentIndex – and beside each the
   * bounding box of that segment (src/world/seggrid.h), padded by half the
   * carriageway + the wider sidewalk + 0.5 m.  That is wider than anything
   * `surfaceAt` accepts from the segment (at most half + the sidewalk of that
   * side, or √(reach² + 0.04) at the open end of a road), so the box only
   * turns away points the projection would turn away too – it saves fetching
   * the edge and projecting.  Put in and taken out with the segments in
   * `indexEdge`; it depends on the centre line, the width and the sidewalks
   * only, which an edge keeps for its life (the cuts do not matter to it).
   */
  SegGrid segGrid_{40};
  Grid2<Node*> nodeGrid_{40};
  /** what the last `remove` took out of the world (kept until the next one) */
  std::vector<std::unique_ptr<Edge>> goneEdges_;
  std::vector<std::unique_ptr<Node>> goneNodes_;

  /** 2.2: between replaceBegin and replaceEnd – what is to be put in, and the junctions to be made whole again */
  WorldChunkJson putting_;
  std::vector<std::pair<int, NodeJson>> rejoin_;
  bool replacing_ = false;
  /** Take one road out of the world (its index, its crossings, its place at its junctions) – it lives on in `goneEdges_`. */
  void takeEdge(Edge& e);

  double bestY_ = 0;
  double bestScore_ = 0;
  bool bestFound_ = false;

  Node* stubNode(int id, const std::vector<double>& p, size_t at);
  void newArm(Arm& arm, Node* node, Edge* edge, bool out);
  /** (`x`, `bn`: the crossings and forbidden turns to take instead of the record's own – a map in one piece keeps them in lists of their own) */
  Edge* addEdge(int id, const EdgeJson& ej, const std::vector<EdgeCrossingJson>* x = nullptr, const std::vector<int>* bn = nullptr);
  Node* completeNode(int id, const NodeJson& nj);
  /** Compute the cached geometry of an edge and index its segments (`on`), or take it out of the index again. */
  void indexEdge(Edge& e, bool on);
  /**
   * Candidate selection for `surfaceAt`: where decks overlap, the highest
   * surface that is not above the reference wins; on the same level the
   * smaller lateral score (more "inside" its road) wins.
   */
  void consider(SurfaceHit& out, double y, double score, Edge* edge, Node* node, double s, double off, int zone, int surf);
};

/**
 * Pipeline helper: create a `World` whose cuts have not been computed yet,
 * compute them, and write them back into the JSON.
 */
void computeAllCuts(WorldJson& json);

inline bool hasFlag(const Edge& e, int flag) { return (e.flags & flag) != 0; }

/** 2.4 (lane u): has the direction `dir` (+1 a → b, −1 b → a) of the road a bus lane – its right-most lane, where it has two or more? */
inline bool busLaneOf(const Edge& e, int dir) { return (e.busLanes & (dir > 0 ? BL_FORWARD : BL_BACKWARD)) != 0 && (dir > 0 ? e.lanesF : e.lanesB) >= 2; }

}  // namespace fs
