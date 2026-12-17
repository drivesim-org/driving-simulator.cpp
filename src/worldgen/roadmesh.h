// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/roadmesh.ts @ v1.7.7 (+17)
/**
 * @file roadmesh.h
 * @brief Procedural road-surface, kerb, sidewalk, bridge, junction, and lane-marking mesher.
 *
 * Translates the logical road graph (`World::edges` and `World::nodes`) into tile-partitioned
 * triangle meshes in a `TileSet` across three render layers:
 * - `Layer::ground`: carriageways, paved street-side parking bays, `GM_SETT` drainage gutters,
 *   3D chamfered granite kerbs, cross-section strips (verges, cycle tracks, sidewalks), terrain
 *   skirts, and triangulated junction polygons (`JunctionShape::ring`).
 * - `Layer::struct_`: bridge decks, fascias, solid parapets, open pedestrian railings, and
 *   terrain-seated piers (plus horizontal `TileData::collSeg` barrier segments).
 * - `Layer::mark`: RMS-compliant painted lane dividers, bus-lane boundaries, edge lines, stop
 *   and give-way bars, `turn:lanes` arrows, 2+1 merge arrows (Zeichen 297.1), cycle-lane
 *   stripes/bicycles, marked parking-bay ticks, and zebra/signal pedestrian crossings.
 *
 * ### Elevation & Physics Coupling
 * Every vertex height is sampled directly from `World::edgeY` (plus `calmLift` on the
 * carriageway) or `World::planeY`, guaranteeing zero vertical drift between visual road
 * geometry and the vehicle physics surface queries.
 *
 * ### Pipeline Placement & Callers
 * Runs offline over full map blocks during map generation and incrementally inside the
 * in-game world editor (`editor/tools/roadregen.cpp`, `worldgen/streetpaint.cpp`) using the
 * per-edge / per-node entry points and `RoadMeshOnly` filter. Each emitted road and junction
 * is tagged with its Tile v3 owner key (`1 + 2*edgeId`, `2 + 2*nodeId`) via `OwnerScope`.
 */
#pragma once

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "world/world.h"
#include "worldgen/meshacc.h"
#include "worldgen/parking.h"
#include "worldgen/streetpaint.h"

namespace fs::gen {

/**
 * Predicate filter restricting `RoadMesher::build` and `addStreetDetail` to a subset of edges
 * and nodes (used by incremental editor rebuilds to regenerate only edited corridors).
 */
struct RoadMeshOnly {
  std::function<bool(const Edge& e)> edge;
  std::function<bool(const Node& n)> node;
};

/**
 * External terrain, clearance, roadside-feature, and world-rule callbacks injected into
 * `RoadMesher` so offline mapgen and live editor rebuilds share one meshing implementation.
 */
struct RoadMeshOptions {
  /** Natural terrain elevation query (x, z) -> Y (m) used to seat bridge piers to ground. */
  std::function<double(double x, double z)> ground;
  /** Clearance predicate returning true if a parapet segment (x1,z1)-(x2,z2) at deck elevation y intrudes into another road's lane. */
  std::function<bool(double x1, double z1, double x2, double z2, double y)> inLane;
  /** Lookup returning mapped roadside features (e.g. bus stops) for `edge` so `sideParking` leaves clear zones around them. */
  std::function<const std::vector<EdgeFeature>*(int edge)> features;
  /** Lookup returning mapped parking-strip trees for `edge` so `sideParking` carves tree-bulb gaps around trunks. */
  std::function<const std::vector<StripTree>*(int edge)> stripTrees;
  /** Optional predicate pair restricting `build()` to a subset of edges and nodes. */
  std::optional<RoadMeshOnly> only;
  // --- 2.3, the world editor (lane H, N7): world rules (patch/worldrules.h) ---
  /** Per-edge verge widths `{vergeWithoutWalk, vergeBehindWalk}` in meters (defaults to `{1.7, 0.5}` when unset). */
  std::function<std::array<double, 2>(const Edge& e)> verges;
  // --- lane H: end ---
};

/** Counters accumulated by `RoadMesher` across edges, junctions, paint quads, and bridges. */
struct RoadMeshStats {
  int edges = 0;
  int junctions = 0;
  int paintQuads = 0;
  int bridges = 0;
};

/**
 * Single cross-sectional sample along an edge polyline produced by `stationsOf`.
 *
 * Offsets are evaluated as `(x + nx * off * scale, z + nz * off * scale)`, where `(nx, nz)` is
 * the unit left normal `(tz, -tx)` and `scale` is the clamped corner mitre factor (`<= 2.2`)
 * preserving ribbon width across polyline bends and zero-cut 2-arm joints.
 */
struct Station {
  double s = 0;
  double x = 0;
  double z = 0;
  /** Unit left normal `(tz, -tx)` in world XZ and clamped corner mitre scale (`[1.0, 2.2]`). */
  double nx = 0;
  double nz = 0;
  double scale = 1;
};

/**
 * Stateful procedural road mesher emitting road, junction, bridge, marking, and street-detail
 * geometry into a target `TileSet`.
 */
class RoadMesher {
 public:
  RoadMeshStats stats;
  /** Aggregated street-detail counters populated after `build()` runs `addStreetDetail`. */
  std::optional<StreetDetailStats> detail;

  /** Constructs a mesher bound to `world` (for elevations and graph topology) and output `ts`. */
  RoadMesher(World& world, TileSet& ts, RoadMeshOptions opt);

  /**
   * Executes the full road-meshing pass in deterministic ID order:
   * 1. All edge ribbons, kerbs, cross-sections, skirts, and bridges (`edge`).
   * 2. All junction polygons, corner gutters, kerbs, and corner pavements (`junction`).
   * 3. All longitudinal/transverse lane markings and side markings (`markings`).
   * 4. All pedestrian crossings (`crossings`).
   * 5. Secondary street details via `addStreetDetail` (shark teeth, build-outs, mouths, zigzags, road text, cycle crossings).
   */
  void build();

  // Per-primitive entry points used by incremental editor regeneration (`editor/tools/roadregen.cpp`).
  /** Emits carriageway, gutters, chamfered kerbs, sidewalk/verge/track strips, skirts, and bridge structures for one edge. */
  void edge(const Edge& e);
  /** Triangulates and emits a junction's `JunctionShape::ring`, cul-de-sac skirt or corner gutters, chamfered kerbs, and pavements. */
  void junction(const Node& n);
  /** Emits all RMS lane dividers, bus-lane boundaries, edge lines, stop/give-way bars, arrows, and side markings for one edge. */
  void markings(const Edge& e);
  /** Emits pedestrian crossings across all edges in `world.crossings` (filtered by `opt.only`), tagging each with its edge owner. */
  void crossings();
  /** Emits zebra (`XING_ZEBRA`) and signalized (`XING_SIGNAL`) pedestrian crossings belonging to a single edge. */
  void crossingsOf(const Edge& e);

 private:
  World& world;
  TileSet& ts;
  const RoadMeshOptions opt;

  /**
   * Evaluates a 3D polyline along `st` at lateral offset `off` (+ = left of a->b) and vertical
   * delta `dy` above `World::edgeY`. When `carriageway` is true, adds `calmLift(e, s)` over
   * traffic-calming tables and humps.
   */
  std::vector<double> line(const Edge& e, const std::vector<Station>& st, double off, double dy, bool carriageway = false);
  /** Emits an open bridge walkway railing (concrete edge fascia, posts every ~2 m, dual horizontal rails, and `collSeg` barriers) over station range `[i0, i1]`. */
  void railing(const Edge& e, const std::vector<Station>& st, int side, double out, double yWalk, size_t i0, size_t i1, const std::vector<double>& centre, double deck);
  /** Emits bridge parapets or open railings (split around `opt.inLane` overlaps), deck soffit, collision segments, and clearance-checked piers. */
  void bridge(const Edge& e, const std::vector<Station>& st, const std::vector<double>& centre);
  /** Appends one 3D road-surface point `(x, y, z)` at `(s, off)` lifted by `PAINT_LIFT` (+ `calmLift` on the carriageway) into `out`. */
  void pt(const Edge& e, double s, double off, std::vector<double>& out);
  /** Emits a continuous painted stripe along `[sa, sb]` at offset `off` and width `width` into `Layer::mark`, subdivided at `0.5 m` over calming or `2.5 m` elsewhere. */
  void stripe(const Edge& e, double sa, double sb, double off, double width, int mat);
  /** Emits a dashed white stripe along `[sa, sb]` phase-locked to station multiples of `(dash + gap)`. */
  void dashed(const Edge& e, double sa, double sb, double off, double width, double dash, double gap);
  /** Emits a single transverse painted bar (stop bar, give-way tick, or zebra stripe) centered at station `s` spanning offsets `[o0, o1]` with length `len`. */
  void bar(const Edge& e, double s, double o0, double o1, double len, int mat);
  /** Emits a straight painted segment in `(station, offset)` space from `(sa, oa)` to `(sb, ob)` with stroke width `width`. */
  void paintLine(const Edge& e, double sa, double oa, double sb, double ob, double width, int mat);
  /** Emits a stylized bicycle pictogram centered at `(s, off)` oriented in direction `dir` (+1 along a->b, -1 opposite). */
  void bicycle(const Edge& e, double s, double off, int dir);
  /** Emits cycle-lane paint (`Schutzstreifen` dashed vs `Radfahrstreifen` solid + red fill + 50 m bicycles) and marked parking-bay lines for both sides of `e`. */
  void sideMarkings(const Edge& e, double s0, double s1);
  /** Parses an OSM `turn:lanes` pipe-delimited string and stamps directional arrows at two setback distances ahead of `stopS`. */
  void arrows(const Edge& e, const std::string& turn, bool fwd, double edgeOff, double lw, int lanes, double stopS);
  /** Emits one smooth RMS/StVO Zeichen 297 lane direction arrow (5 m urban, 7.5 m rural via `stretch`) combining through/left/right heads at `(s, off)`, laterally clamped inside `min(0.95, 0.36*lw)`. */
  void arrow(const Edge& e, double s, double off, int dir, bool through, bool left, bool right, double stretch = 1, double lw = 3.0);
  /** Emits a smooth swept German Zeichen 297.1 bent merge arrow warning that a 2+1 passing lane is ending, clamped inside `min(0.95, 0.36*lw)`. */
  void mergeArrow(const Edge& e, double s, double off, int dir, double stretch = 1, double lw = 3.0);
};

/**
 * Samples an edge polyline between stations `s0` and `s1` at spacing `<= maxStep`, preserving
 * every interior polyline vertex, optional extra break stations (calming ramps, driveway
 * drop-kerb transitions), and mitred normals (including bisected continuations across plain
 * zero-cut 2-arm joints).
 */
std::vector<Station> stationsOf(const Edge& e, double s0, double s1, double maxStep, const std::vector<double>* extra = nullptr);

}  // namespace fs::gen
