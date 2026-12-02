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
 * Not made anew yet: bridges' structures, and the street detail of the map's build (calming, road
 * texts, zigzags, median fills, traffic islands) – what of it lies in a masked footprint is gone
 * until that stage of the mesher is in the game.
 */
#pragma once

#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/geom.h"
#include "render/tiles.h"
#include "world/world.h"
#include "worldgen/meshacc.h"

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
  /** the editor is changing roads itself just now (`before` … `after`): what comes meanwhile is its own */
  bool editing = false;
  /** The world has changed: everything marked is meshed anew and put into the loaded tiles. */
  void after();
  /** A tile came (again): its part of what was made anew. */
  void tileCame(const std::string& key);
  /** Nothing is made anew any more: the tiles are as their files have them. */
  void clear();

  size_t roads() const { return edges_.size(); }
  size_t junctions() const { return nodes_.size(); }
  /** the tiles that hold something made anew */
  const std::set<std::string>& tilesTouched() const { return touched_; }
  /** Is a place (world metres) inside the footprint of something that was made anew? */
  bool masked(double x, double z) const;
  /** what the last `after` made: for tests and whoever counts triangles */
  const gen::TileSet* made() const { return made_.get(); }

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
  };
  /** where a junction lay: its outline and how far beyond it its corners reach */
  struct NodeFoot {
    std::vector<double> ring;
    double reach = 0;
    double minX = 0, minZ = 0, maxX = 0, maxZ = 0;
  };
  std::unordered_map<int, RoadFoot> roadFeet_;
  std::unordered_map<int, NodeFoot> nodeFeet_;
  std::unique_ptr<gen::TileSet> made_;
  int gx0_ = 0, gz0_ = 0;
  std::set<std::string> touched_;

  void apply(const std::string& key);
  void mark(const std::vector<int>& edges, const std::unordered_map<int, EdgeJson>* base);
};

}  // namespace fs::ed
