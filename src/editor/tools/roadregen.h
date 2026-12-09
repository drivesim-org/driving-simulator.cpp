// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The picture of roads made anew while they are edited (docs/EDITOR.md 4.9, slice R1): when a
 * road's record changes in a way that shows – its lanes, its width, its pavements – the road, the
 * junctions at its ends and the roads that meet there are meshed again by the map's own mesher
 * (src/worldgen/roadmesh.h) and drawn as overlay meshes of the tiles they lie in, while the
 * triangles the tiles' baked meshes hold of them are masked out.
 *
 * What the baked meshes hold is known by the footprints the roads and junctions had when they were
 * first touched (`before`).  Everything made anew so far is meshed together each time (the sets are
 * small: an editing session's roads), and kept, so that a tile that comes (again) gets its part.
 *
 * With them the street detail (worldgen/streetpaint.h: teeth of tables, build-outs, zigzags, road
 * texts, mouths over a pavement, cycle crossings) and the medians' ground (worldgen/median.h); since 2.6 (lane n) what
 * stands on them – a median's hedge, a build-out's shrub and beacon – is drawn and collided with too.  Not
 * made anew yet: traffic islands – what of them lies in a masked footprint is gone until that stage
 * of the mesher is in the game.  Of a bridge, the structures (deck sides, parapets, piers) are made
 * anew from the road as it is now, and the tiles' own masked within its footprint; the parapets'
 * collision walls stay where the map has them (a tile's list).
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/geom.h"
#include "render/tiles.h"
#include "world/world.h"
#include "worldgen/meshacc.h"
#include "worldgen/streetpaint.h"
#include "worldgen/tunnel.h"

namespace fs::ed {

/** Does a change of this member of a road's record show in its picture? */
bool roadMemberShows(const std::string& key);

class RoadRegen {
 public:
  RoadRegen(TileManager* tiles, World& world);

  /**
   * Roads are about to change (their numbers): they, the junctions at their ends and the roads that
   * meet there are marked – the footprints of those not marked before are taken now, from the world
   * as it still is.
   */
  void before(const std::vector<int>& edges);
  /**
   * Roads that came into the world changed already (a patch applied when their piece of the map was read):
   * marked like `before`, their footprints from the world as it is, but as wide as the records the map's own
   * files have of them (`base`, by the roads' numbers; a road not in it: as it is) – what the baked meshes show.
   */
  void adopt(const std::vector<int>& edges, const std::unordered_map<int, EdgeJson>& base);
  /** (lane A, R2) A road patches took away (`was`: its record in the map's files): what the tiles show of it is masked out. */
  void gone(int id, const EdgeJson& was);
  /**
   * (lane A, R2) Roads whose line or ends changed: what the tiles show where they lie now is masked too (a median
   * under a road made of both carriageways, a path under a road moved there) – kept under a key of their own (the
   * road's number −1, negative), replaced each time (gone with the road).
   */
  void cover(const std::vector<int>& edges);
  /** the editor is changing roads itself just now (`before` … `after`): what comes meanwhile is its own */
  bool editing = false;
  /** The world has changed: everything marked is meshed anew and put into the loaded tiles. */
  void after();
  /** A tile came (again): its part of what was made anew. */
  void tileCame(const std::string& key);
  /**
   * The paint patches take away in a tile (lane B, editor/tools/baked.h: x, z, radius): what is made anew of the
   * roads' paint leaves it out there as well – the baked paint is masked there anyway.  Null: none is taken away.
   */
  std::function<std::vector<std::array<double, 3>>(const std::string& key)> paintGone;
  // --- lane H (N7): world rules ---
  /** the verges of a road as the world rules have them (worldgen/roadmesh.h RoadMeshOptions::verges; null: the map's build's) */
  std::function<std::array<double, 2>(const Edge& e)> verges;
  // --- lane H: end ---
  /** The paint taken away changed: the tile's paint made anew is put in again without it. */
  void repaint(const std::string& key);
  /** Nothing is made anew any more: the tiles are as their files have them. */
  void clear();
  // --- lane B (R4, for lane A): the mask follows the roads as they are now ---
  /**
   * the first numbers of roads and junctions a patch makes (PatchSet::firstEdge / firstNode; -1: not known): one of
   * those that is not in the world any more (an undone new road, the piece of a road it cut off, their junctions)
   * has nothing baked under it – `after` forgets its footprint, so that what it masked comes back
   */
  int firstEdge = -1;
  int firstNode = -1;
  /** Forgets those footprints (and those `cover` took of roads that are gone); whether any went. */
  bool forgetGone();
  // --- lane B (R4): end ---

  size_t roads() const { return edges_.size(); }
  size_t junctions() const { return nodes_.size(); }
  /** the tiles that hold something made anew */
  const std::set<std::string>& tilesTouched() const { return touched_; }
  /** Is a place (world metres) inside the footprint of something that was made anew? */
  bool masked(double x, double z) const;
  /** … inside the footprint of a bridge made anew (its structures: the tiles' own are masked out there) */
  bool bridgeMasked(double x, double z) const;
  size_t bridges() const { return bridgeRoads_.size(); }
  // --- 2.4, lane x (N2): roads below the ground ---
  /** the roads made anew that lie below the ground somewhere (cuttings, tunnels): the terrain is opened over them */
  const std::set<int>& openRoads() const { return openRoads_; }
  /** what the last `after` made of them: tubes, portals, walls */
  const gen::TunnelStats& tunnels() const { return tunnels_; }
  /** Is the terrain at (x, y, z) – the middle of one of its triangles – opened over one of them? */
  bool terrainOpened(double x, double y, double z) const;
  /** told the collision walls of what was made anew in a tile (bridges' parapets, cuttings', tubes' walls) – null: none there */
  std::function<void(const std::string& key, const std::vector<double>* walls)> walls;
  // --- lane x: end ---
  // --- 2.6 lane n --- (what stands on the roads made anew: a median's hedge, a build-out's shrub and beacon – made by
  // the street detail and the medians into `made()`'s structures and walls, drawn and collided with as the bridges')
  /**
   * Is the middle of a triangle of a tile's own structures something that stood on a road made anew – on one of the
   * build-outs' beds the tiles show on it, up to 2.5 m above the road (the bed's shrub, its beacon), or where the
   * hedge stands in the median beside a carriageway that has or had one?  Those are masked out: what stands there
   * now is made anew.  (Nothing else on a carriageway or in a median: a tram's rails are structures of the tile, too.)
   */
  bool furnitureMasked(double x, double y, double z) const;
  /** … of it the medians only: also asked for a tile's own walls (the hedge's line) */
  bool hedgeMasked(double x, double y, double z) const;
  /** the walls of what stands on the roads made anew in a tile (the hedges': x1, z1, x2, z2, base – five numbers each); null: none */
  const std::vector<double>* furnitureWallsOf(const std::string& key) const;
  /** the structures made anew of a tile that are not a bridge's (triangles), and their walls (x1, z1, x2, z2, base – five numbers each) */
  size_t furnitureTriangles(const std::string& key) const;
  size_t furnitureWalls(const std::string& key) const;
  // --- lane n: end ---
  /** what the last `after` made: for tests and whoever counts triangles */
  const gen::TileSet* made() const { return made_.get(); }
  /** … and of it the street detail (worldgen/streetpaint.h) */
  const gen::StreetDetailStats& detail() const { return detail_; }

 private:
  TileManager* tiles_;
  World& world_;
  std::set<int> edges_;
  std::set<int> nodes_;
  /** where a road lay: its centre line, the stretch between its junctions, how far to each side */
  struct RoadFoot {
    Polyline3 pl;
    double s0 = 0, s1 = 0, left = 0, right = 0;
    double minX = 0, minZ = 0, maxX = 0, maxZ = 0;
    // --- 2.6 lane n --- (what stands on the road: the build-outs' shrubs and beacons, the median's hedge)
    /** half its carriageway as the tiles show it, the MEDIAN bits it had, whether it was a bridge or a tunnel */
    double half = 0;
    int median = 0;
    bool deck = false;
    /** the build-outs' beds the tiles show on it: from, to (stations of `pl`), side (+1 left), depth – a little more than the bed */
    std::vector<std::array<double, 4>> beds;
    // --- lane n: end ---
  };
  /** where a junction lay: its outline and how far beyond it its corners reach */
  struct NodeFoot {
    std::vector<double> ring;
    double reach = 0;
    double minX = 0, minZ = 0, maxX = 0, maxZ = 0;
  };
  std::unordered_map<int, RoadFoot> roadFeet_;
  std::unordered_map<int, NodeFoot> nodeFeet_;
  // (lane H: the footprints by the cells of a grid – `masked` is asked for every triangle of a tile; built when asked, anew after a change)
  mutable std::unordered_map<long long, std::vector<const RoadFoot*>> roadCells_;
  mutable std::unordered_map<long long, std::vector<const NodeFoot*>> nodeCells_;
  mutable bool indexed_ = false;
  void index() const;
  std::unique_ptr<gen::TileSet> made_;
  /** the structures of the bridges among the roads made anew (deck sides, parapets, piers), by themselves */
  std::unique_ptr<gen::TileSet> bridges_;
  /** the bridges' footprints: where the tiles' own structures are masked out (the roads' numbers) */
  std::set<int> bridgeRoads_;
  gen::StreetDetailStats detail_;
  /** (2.4, lane x) the roads below the ground among those made anew, and what was made of them */
  std::set<int> openRoads_;
  gen::TunnelStats tunnels_;
  // --- 2.6 lane n ---
  /**
   * per one-way road made anew whose median has or had a hedge: the side the median lies on, the stretch looked at
   * (stations) and, at even steps along it, how far from the centre line the middle of the median lies (NaN: no other
   * carriageway in sight there) – the hedge stands along that middle
   */
  struct HedgeBand {
    int side = 1;
    double s0 = 0, s1 = 0;
    std::vector<double> mid;
  };
  std::unordered_map<int, HedgeBand> hedgeReach_;
  const gen::TileData* furnitureOf(const std::string& key) const;
  // --- lane n: end ---
  int gx0_ = 0, gz0_ = 0;
  std::set<std::string> touched_;

  void apply(const std::string& key);
  void putPaint(const std::string& key, const gen::TileData* t);
  void mark(const std::vector<int>& edges, const std::unordered_map<int, EdgeJson>* base);
};

}  // namespace fs::ed
