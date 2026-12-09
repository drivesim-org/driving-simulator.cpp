// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/roadmesh.ts @ v1.7.7 (+17)
/**
 * Road geometry: carriageway ribbons, junction areas, kerbs, sidewalks,
 * verges, bridge structures and all painted markings.
 *
 * Heights always come from World.edgeY / World.planeY, i.e. exactly the
 * surface the physics uses.
 *
 * (In the map's build this runs over a whole block; in the game it makes the roads of the
 * editor's changes anew – docs/EDITOR.md 4.9.)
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

struct RoadMeshOnly {
  std::function<bool(const Edge& e)> edge;
  std::function<bool(const Node& n)> node;
};

struct RoadMeshOptions {
  /** natural terrain height (for bridge piers) */
  std::function<double(double x, double z)> ground;
  /** would a wall from (x1, z1) to (x2, z2) at height y stand in a lane? (a parapet is left out there) */
  std::function<bool(double x1, double z1, double x2, double z2, double y)> inLane;
  /** the mapped things on each road (by its number): where bus stops keep the parking bays away (parking.ts) */
  std::function<const std::vector<EdgeFeature>*(int edge)> features;
  /** the mapped trees standing in each road's parking strips (mapgen/roadside.ts): their bays become tree bulbs */
  std::function<const std::vector<StripTree>*(int edge)> stripTrees;
  /** build only these roads and junctions */
  std::optional<RoadMeshOnly> only;
  // --- 2.3, the world editor (lane H, N7): world rules (patch/worldrules.h) ---
  /** how wide the verge is between a road and the grass: beside a carriageway without a pavement, behind a pavement (m; null: 1.7 and 0.5 as the map's build) */
  std::function<std::array<double, 2>(const Edge& e)> verges;
  // --- lane H: end ---
};

struct RoadMeshStats {
  int edges = 0;
  int junctions = 0;
  int paintQuads = 0;
  int bridges = 0;
};

struct Station {
  double s = 0;
  double x = 0;
  double z = 0;
  /** left normal (unit) and mitre scale */
  double nx = 0;
  double nz = 0;
  double scale = 1;
};

class RoadMesher {
 public:
  RoadMeshStats stats;
  /** calming, mouths, zigzags, road text, cycle crossings (worldgen/streetpaint.h) – after `build` */
  std::optional<StreetDetailStats> detail;

  RoadMesher(World& world, TileSet& ts, RoadMeshOptions opt);

  void build();

  // (the parts of `build`, for the game: one road, one junction at a time)
  void edge(const Edge& e);
  void junction(const Node& n);
  void markings(const Edge& e);
  /** the crossings of every road (`only`: of those roads) */
  void crossings();
  /** … of one road */
  void crossingsOf(const Edge& e);

 private:
  World& world;
  TileSet& ts;
  const RoadMeshOptions opt;

  /** Lateral line along stations: offset `off` (+ = left) and height delta `dy`; `carriageway`: raised over tables and humps. */
  std::vector<double> line(const Edge& e, const std::vector<Station>& st, double off, double dy, bool carriageway = false);
  void railing(const Edge& e, const std::vector<Station>& st, int side, double out, double yWalk, size_t i0, size_t i1, const std::vector<double>& centre, double deck);
  void bridge(const Edge& e, const std::vector<Station>& st, const std::vector<double>& centre);
  /** Point on the road surface at station s and lateral offset. */
  void pt(const Edge& e, double s, double off, std::vector<double>& out);
  /** Painted stripe along the road between stations sa..sb at lateral offset. */
  void stripe(const Edge& e, double sa, double sb, double off, double width, int mat);
  void dashed(const Edge& e, double sa, double sb, double off, double width, double dash, double gap);
  /** Transverse bar (stop line etc.): from offset o0 to o1 at station s, `len` long along the road. */
  void bar(const Edge& e, double s, double o0, double o1, double len, int mat);
  /** A painted line from (station, offset) a to b, `width` wide: bay lines, the parts of a bicycle. */
  void paintLine(const Edge& e, double sa, double oa, double sb, double ob, double width, int mat);
  /** The bicycle of a cycle lane, painted lying along it; `dir` +1 pointing along a→b. */
  void bicycle(const Edge& e, double s, double off, int dir);
  /** Cycle lanes (their line, colour and bicycles) and the lines of marked parking bays, on each side. */
  void sideMarkings(const Edge& e, double s0, double s1);
  void arrows(const Edge& e, const std::string& turn, bool fwd, double edgeOff, double lw, int lanes, double stopS);
  /** One arrow, 5 m long (× `stretch`), tip pointing in driving direction. */
  void arrow(const Edge& e, double s, double off, int dir, bool through, bool left, bool right, double stretch = 1);
  /** 2.5.0 (lane z): the arrow before the end of a 2+1 road's passing lane (Zeichen 297.1), at station `s`, offset `off` */
  void mergeArrow(const Edge& e, double s, double off, int dir, double stretch = 1);
};

/** Stations along an edge between s0 and s1 with mitred normals at polyline vertices. */
std::vector<Station> stationsOf(const Edge& e, double s0, double s1, double maxStep, const std::vector<double>* extra = nullptr);

}  // namespace fs::gen
