// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (the world editor, G3 – docs/EDITOR.md 7.3 "Maps' segmenter / combiner", docs/MAPCUT.md): the overlap page's
 * model, without any screen – the regions of the world as boxes with their real tile sets, where two of them hold the
 * same tiles, who keeps such a tile (the newer build, the larger region, the first chosen, by hand per tile, or the
 * side of a drawn line), and the **plan** it all makes (patch/mapcut.h `MapPlan`) – which `maptool --plan` carries out
 * on the admin's machine or in CI.  The page (ui/editor/mapsui.h) draws it on the world map and takes the taps.
 */
#pragma once

#include <array>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "patch/mapcut.h"
#include "spatial/grid.h"
#include "world/regions.h"
#include "world/types.h"

namespace fs::ed {

/** A region on the page: from the regions' index, its tiles once its map.json was read. */
struct PlanRegion {
  std::string id;
  std::string name;
  /** its map.json, relative to map-assets/ (the site's own map: "map.json" of the site) */
  std::string map;
  std::array<double, 4> box{0, 0, 0, 0};
  /** its map.json was read (its tiles, its build) – or could not be */
  bool loaded = false;
  bool failed = false;
  GridSet tiles;
  int tileCount = 0;
  std::string generated;
};

/** Two chosen regions that hold the same tiles. */
struct PlanOverlap {
  /** indices into `chosen` */
  int a = 0;
  int b = 0;
  /** how many tiles both hold (by their tile sets; until both are read: by their boxes, in whole tiles) */
  int tiles = 0;
  bool exact = false;
};

class MapPlanner {
 public:
  /** at most this many regions put together in one plan */
  static constexpr size_t MAX_CHOSEN = 6;

  std::vector<PlanRegion> regions;
  /** the regions chosen (indices into `regions`), in the order they were tapped – the plan's order */
  std::vector<int> chosen;
  /** who keeps a tile two chosen regions hold, when nothing else says: "newer" | "larger" | "first" */
  std::string keep = "newer";
  /** tiles given to a chosen region by hand: tile key → index into `chosen` */
  std::map<std::string, int> byHand;
  /** the line drawn: x, z, … (world metres) */
  std::vector<double> line;
  /** what a tap on the map does: "" choose a region, "hand" give the tile to the next region that has it, "line" put a point of the line */
  std::string tool;

  /** The regions of the index (the site's own map among them, as the world layer has it). */
  void setRegions(const std::vector<Region>& list);
  /** Its map.json read: its tiles and build. */
  void loaded(int region, const MapIndexJson& index);
  void loadFailed(int region);
  /** Choose a region or take it out again (by hand and the line forgotten when the choice changes); false: too many. */
  bool toggle(int region);
  /** the region under a place (the smallest box that holds it), -1 none */
  int regionAt(double x, double z) const;
  /** the chosen region's colour slot (0 … MAX_CHOSEN − 1), -1 not chosen */
  int slotOf(int region) const;

  /** where two chosen regions overlap, each pair once */
  std::vector<PlanOverlap> overlaps() const;
  /** every two regions whose boxes overlap (indices into `regions`) – the page marks them on the whole map */
  std::vector<std::pair<int, int>> boxOverlaps() const;
  /** the chosen regions that hold a tile (indices into `chosen`) */
  std::vector<int> holders(int ix, int iz) const;
  /** who keeps a tile by the plan as it stands (index into `chosen`; -1 none of them holds it) – as maptool decides */
  int ownerOf(int ix, int iz) const;

  /** A tap on the map: by `tool` – the tile to the next region that holds it, or a point of the line. */
  void tap(double x, double z);

  /** Can the chosen regions be combined (two or more, all read)?  Can the one chosen be split (one, a line)? */
  bool canCombine() const;
  bool canSplit() const;
  /** The plans: combining the chosen regions; splitting the one chosen along the line. */
  patch::MapPlan combinePlan() const;
  patch::MapPlan splitPlan() const;
  /** the plan's file name and the command that carries it out on the admin's machine */
  static std::string fileName(const patch::MapPlan& plan);
  static std::string command(const patch::MapPlan& plan);
};

}  // namespace fs::ed
