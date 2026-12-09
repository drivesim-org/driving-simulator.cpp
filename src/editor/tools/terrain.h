// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Slice R5 (lane C; docs/EDITOR.md 5.8 "Terrain", 4.9 "terrain"): the ground shaped – the editor's side.
 *
 *  - Brushes: raise, lower, flatten (to a height picked by a tap, or the one under the finger where a stroke begins),
 *    smooth – each with a radius and a strength, a dab at a time along a stroke (`brushDelta`).
 *  - A mountain or hill from a tap: a radius, a height at its top, a form (dome, cone, rugged – the last with value
 *    noise of a seed: the same mountain in every game) (`mountainAt`); a hill inside an outline drawn by taps, highest
 *    where it lies furthest inside (`outlineHillAt`); a ramp between two places (`rampAt`).
 *  - Roads keep or follow.  By default every road stays where it is: the change fades to nothing towards a road's
 *    pavements (`RoadKeep`: none on the road and its pavements, all of it `KEEP_BLEND` metres beyond) – no road is
 *    buried, none left floating.  Roads that follow (the roads selected, or all the stroke reaches) take the change
 *    under them too, and their centre lines (and the junctions at their ends) go up and down with the ground: `geom`
 *    of the road, `set` of the junctions' heights – the road's picture is made anew (R1).
 *  - "Sink the ground under this road" (`sinkOps`): where the terrain lies above a road – or above its pavement –
 *    it is lowered to a few centimetres below it, and the ground round it falls off at one in one.  Lane D's
 *    validator finds such places (`groundAboveRoad`; finding 'groundOverRoad', fix 'sinkGround').
 *  - "The road follows the ground" (`followOps`): a road kept while the ground round it was changed is laid onto
 *    the ground beside it.
 *
 * A change is gathered in a `TerrainChange` – the change of every point of the loaded tiles' grids of heights it
 * reaches, put into the tiles' heights at once (the preview while a finger moves: only the touched rows of a tile's
 * terrain are moved, patch/terrain.h) – and becomes one step: one `raster` operation per tile (patch/terrain.h),
 * which the applier puts on the tiles' own heights from then on, at load and live.
 */
#pragma once

#include <functional>
#include <limits>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

#include "editor/editor.h"

namespace fs::ed {

/** how far beyond a road's pavement the ground takes a change in full (m) */
inline constexpr double KEEP_BLEND = 6;
/** how far below a road "sink the ground" lays the terrain (m) */
inline constexpr double SINK_CLEARANCE = 0.05;
/** from how far above a road the terrain is a finding (m) */
inline constexpr double GROUND_OVER_ROAD = 0.1;

/** A brush: 'raise' | 'lower' | 'flatten' | 'smooth'. */
struct TerrainBrush {
  std::string tool = "raise";
  /** metres */
  double radius = 10;
  /** raise / lower: metres at the middle of a dab; flatten / smooth: the share of the way to the aim (0 … 1) */
  double strength = 0.5;
  /** flatten: the height aimed at (NaN: not picked yet) */
  double height = std::numeric_limits<double>::quiet_NaN();
};

/** how much of a dab a point at distance `d` gets (1 in the middle, 0 at the rim and beyond; smooth) */
double brushFalloff(double d, double radius);
/**
 * A dab's change of a point at distance `d` from its middle, whose height is `y`: `around` is the mean of the
 * heights of its neighbours (smooth only).  `keep`: the share a road leaves it (RoadKeep::weight).
 */
double brushDelta(const TerrainBrush& b, double d, double y, double around, double keep = 1);

/** A mountain's height above the ground at (dx, dz) from its middle: 'dome' | 'cone' | 'rugged'; 0 beyond `radius`. */
double mountainAt(const std::string& form, double dx, double dz, double radius, double peak, int seed);
/** A hill inside an outline (x, z, …): 0 outside and at its edge, `peak` where it lies deepest inside (`depth`: ringDepth). */
double outlineHillAt(const std::vector<double>& ring, double x, double z, double peak, double depth);
/** how deep inside an outline its innermost place lies (m) */
double ringDepth(const std::vector<double>& ring);
/**
 * A ramp from (ax, az) at height `ha` to (bx, bz) at `hb`, `width` metres wide: the share of the way to its surface a
 * point gets (1 on the ramp, falling to 0 over `blend` metres beside and beyond its ends) and its height there.
 */
double rampAt(double ax, double az, double ha, double bx, double bz, double hb, double width, double blend, double x, double z, double& height);

/**
 * What keeps a road from a change of the ground: 0 on a road (its carriageway and its pavements, its junctions),
 * 1 from `KEEP_BLEND` metres beyond, between them evenly.  Bridges and tunnels keep nothing (the ground under them
 * is free).  The roads `follow` (or all, `followAll`) keep nothing either: they go with the ground.
 */
class RoadKeep {
 public:
  RoadKeep() = default;
  RoadKeep(const World* w, double minX, double minZ, double maxX, double maxZ, std::unordered_set<int> follow = {}, bool followAll = false);
  double weight(double x, double z) const;
  /** the roads that lie there (those that follow among them) */
  std::vector<const Edge*> roads;
  // --- 2.6 lane n --- (a house keeps its ground as a kept road does: its walls are meshes of the tile that no
  // change of heights moves – live, in the game started again or in a bake –, so the ground under it stays, and a
  // hill raised beside it runs out `KEEP_BLEND` metres before its walls)
  /** The outlines of the buildings of the loaded tiles in the box (their collision rings) keep their ground from now on; how many. */
  size_t keepHouses(const TileManager* tiles, double minX, double minZ, double maxX, double maxZ);
  /** One outline (x, z, …) that keeps its ground. */
  void keepRing(const std::vector<double>& ring);
  size_t houses() const { return houses_.size(); }
  // --- lane n: end ---

 private:
  std::vector<const Edge*> keep_;
  std::vector<const Node*> nodes_;
  // (2.6 lane n)
  struct House {
    std::vector<double> ring;
    double minX = 0, minZ = 0, maxX = 0, maxZ = 0;
  };
  std::vector<House> houses_;
};

/** A change of the ground over the loaded tiles, put into their heights as it is made. */
class TerrainChange {
 public:
  explicit TerrainChange(TileManager* tiles = nullptr) : tiles_(tiles) {}
  /**
   * Every point of the loaded tiles' grids within the box changed by what `delta(x, z, y)` says (y: its height now) –
   * all asked first, then all changed (a point on the edge of two tiles is in both).  Returns how many changed.
   */
  int change(double minX, double minZ, double maxX, double maxZ, const std::function<double(double x, double z, double y)>& delta);
  /** the change so far at a place (m) */
  double at(double x, double z) const;
  /** the box of what changed (minX, minZ, maxX, maxZ; empty: nothing) */
  std::vector<double> box() const;
  bool empty() const { return grids_.empty(); }
  /** the tiles' heights as they were before (a stroke broken off) */
  void revert();
  /** one `raster` operation per tile */
  std::vector<patch::Op> ops() const;
  /** the tiles it changed */
  std::vector<std::string> tiles() const;

 private:
  struct Grid {
    int n = 0;
    double cx = 0, cz = 0, size = 0;
    std::vector<float> d;
    std::vector<float> before;
  };
  TileManager* tiles_;
  std::map<std::string, Grid> grids_;
  double minX_ = 1e300, minZ_ = 1e300, maxX_ = -1e300, maxZ_ = -1e300;
};

/** The height of the loaded terrain at a place (NaN: not loaded). */
double terrainHeight(TileManager& tiles, double x, double z);
/** The change patches made to the terrain at a place (the tile's heights now less its file's; 0: none, or not loaded). */
double terrainChangeAt(TileManager& tiles, double x, double z);

/** The surface of a road at a station, as the world has it, at the edge of its carriageway nearer `off` (m). */
double roadSurfaceAt(const World& w, const Edge& e, double s, double off);
/** How far the terrain of a loaded tile lies above a road at its worst place within the tile (≤ 0: nowhere); `x`, `z`: where. */
double groundAboveRoad(const World& w, const LoadedTile& tile, const Edge& e, double& x, double& z);

/** The change "sink the ground under these roads" makes (`change`: added to it; false: nothing to sink). */
bool sinkUnder(TileManager& tiles, const World& w, const std::vector<const Edge*>& roads, TerrainChange& change);
/**
 * The operations that lay roads onto the ground as it is now, by `shift(x, z)`: their centre lines (x, y, z, …) up or
 * down by it, the junctions at their ends with them (`set` of x, y, z).  Roads that would not move are left out.
 */
std::vector<patch::Op> followOps(const Editor& ed, const std::vector<const Edge*>& roads, const std::function<double(double x, double z)>& shift);
/** "The road follows the ground": what a road should rise or fall by at a place to lie as the ground beside it was changed. */
double followShift(TileManager& tiles, const Edge& e, double s);

/** The roads selected (none: an empty list). */
std::vector<const Edge*> selectedRoads(const Editor& ed);

/** A change made a step (its raster operations, and for the roads that follow their lines): one step.  False: nothing changed. */
bool commitTerrain(Editor& ed, const TerrainChange& change, const std::vector<const Edge*>& follow = {});
/** "Sink the ground under this road" for the roads selected: one step.  False: no road, or nothing lies above them. */
bool sinkUnderSelected(Editor& ed);
/** "The road follows the ground" for the roads selected: their lines, and the ground under them, as the ground beside them. */
bool followSelected(Editor& ed);

}  // namespace fs::ed
