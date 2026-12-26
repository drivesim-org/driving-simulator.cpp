// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (the world editor, G3 – docs/EDITOR.md 7.3 "Maps' segmenter / combiner", docs/MAPCUT.md): maps cut into pieces and
 * pieces (or whole maps, overlapping regions) put together into one map – the work of `tools/dev/maptool`, done on the
 * admin's machine or in CI, never on a phone.  The game's overlap page (ui/editor/overlaps) only makes the **plan**.
 *
 * Every map lives in one world frame (origin E 528000 / N 5678000) and its tiles are 500 m squares of one grid, so the
 * question "which map has this place" is asked per tile: the plan gives every tile of the result **one owner** (one of
 * the maps put in).  Then:
 *
 *  - a junction belongs to the map that owns the tile it lies in, and is taken from that map only;
 *  - a road whose both ends are taken stays as it is; a road with one end taken is **cut where it leaves** the owner's
 *    tiles (the place found to the millimetre between two tiles' owners), and ends there at a new junction of kind
 *    "end of the map" (`CTRL_MAP_END`) – what the map build puts where its own map ends; a road with no end taken goes;
 *  - where two maps meet, the ends of the map of both sides that lie on each other (within `tol`, the same class of road,
 *    not two different OpenStreetMap ways) are **stitched**: one junction of two arms – the road goes on – and the route
 *    planner's network (`net.bin.gz`) turns from one into the other;
 *  - the junctions and roads are numbered anew (0 … n − 1, the maps in their order) and written in chunks again
 *    (`w/<cx>_<cz>.json.gz`: a junction in the chunk its place lies in, a road in the chunks of both its ends), with
 *    the signal controllers, crossings, forbidden turns, the planner's ways and turns, the tiles of each owner, the far
 *    view, places, start places, the yard, addresses, airfields, services, timed signs, and the trams' and buses'
 *    tracks, stops, lines and timetables – a line goes along when every track or road it runs on is taken from one
 *    map (else it is dropped, and the tool says so).
 *
 * Segmenting is the plan with one map and a part of its tiles (a box, or one side of a line); combining, the plan with
 * several, each tile to the map the plan says (by hand, per side of a drawn line) or else by a rule: the first map
 * listed, the newer build, the larger region.
 */
#pragma once

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/task.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "spatial/grid.h"
#include "world/types.h"

namespace fs {
class MapFiles;
}

namespace fs::patch {

/** A line drawn over the maps: the tiles whose middle lies on its left (going along it) go to `left`, those on its right to `right` (input indices; -1: not said). */
struct PlanLine {
  std::vector<double> p;  // x, z, x, z, …
  int left = -1;
  int right = -1;
};

/** What the overlap page writes and `maptool --plan` reads (docs/MAPCUT.md "The plan"). */
struct MapPlan {
  /** "segment" (one map, a part of it), "split" (one map into the two sides of a line – two results), "combine" */
  std::string op = "combine";
  /** the result's name (map.json meta.name) and id (its folder under regions/; '' – none said) */
  std::string name;
  std::string id;
  /** the maps put in: their ids (a region's id, '' the site's own map) and where their map.json lies (relative to map-assets/ or a folder) */
  std::vector<std::string> inputs;
  std::vector<std::string> paths;
  /** segment: the box taken [minX, minZ, maxX, maxZ] (none: every tile of the map) */
  std::optional<std::array<double, 4>> box;
  /** segment: the tiles taken (none: as the box says) – keys "ix_iz" */
  std::vector<std::string> tiles;
  /** where maps overlap, who keeps a tile when nothing else says: "first" (the first listed), "newer" (the newer build), "larger" (the map with more tiles) */
  std::string keep = "first";
  /** tiles given to a map by hand: key → input index */
  std::map<std::string, int> byHand;
  /** lines drawn: the tiles on each side to a map (segment/split: `left` 0 – the side taken; split: right 0 too, the second result) */
  std::vector<PlanLine> lines;
  /** how near the ends of two maps must lie to be stitched (m) */
  double tol = 1.0;
};

/** The plan as JSON (`{"fsmapplan": 1, …}`) and back; false (and why) when it is none. */
Json planJson(const MapPlan& plan);
bool parsePlan(const Json& json, MapPlan& out, std::string* why = nullptr);

/** One map put in. */
struct MapInput {
  /** its files – with its part over them (MapLoader::files()), if it has one */
  std::shared_ptr<MapFiles> files;
  /** for messages */
  std::string name;
};

/** A side of a line: +1 left, -1 right (0: on it, or no line). */
int sideOfLine(const std::vector<double>& line, double x, double z);

/** What the work made. */
struct MapCutResult {
  bool ok = false;
  std::string error;
  /** the files of the new map, by their path in its folder (gzipped where the map's files are) */
  std::map<std::string, Bytes> files;
  /** the new index (map.json as written) */
  MapIndexJson index;
  /** what the tool tells */
  std::vector<std::string> notes;
  // counts
  int nodes = 0;
  int edges = 0;
  /** roads cut where they leave their map's tiles, ends of maps stitched, ends left as ends of the map */
  int cut = 0;
  int stitched = 0;
  int ends = 0;
  int tiles = 0;
  /** tiles the plan gives a map that has no file for them (a region whose tiles lie in shared parts) */
  int tilesShared = 0;
  /** (2.6.x, maps lane) lines shortened to the stretch of them that stays; bus lines put together from two maps' halves */
  int linesShortened = 0;
  int linesJoined = 0;
  int chunks = 0;
  int signals = 0;
  /** per input: the tiles it keeps */
  std::vector<int> tilesOf;
  /** the stitches: where (x, z) – for tests and the tool's report */
  std::vector<std::array<double, 2>> stitches;
};

/** Options of the work beyond the plan. */
struct MapCutOptions {
  /** the build time written into map.json (meta.generated) and the files that name it ('' – now) */
  std::string generated;
  /** list tiles the maps have no files for (a region of map-assets: its tiles come out of shared parts) */
  bool sharedTiles = false;
};

/**
 * The plan carried out on the maps (`inputs` in the plan's order; op "split": use `cutMaps` once per side –
 * `splitSide(plan, 0/1)`).  Reads what it needs of each map; nothing is written – the result holds the files.
 */
Task<MapCutResult> cutMaps(std::vector<MapInput> inputs, MapPlan plan, MapCutOptions options = {});

/** The plan of one side of a split: a segment with the line's `left` (side 0) or `right` (side 1) set to the map. */
MapPlan splitSide(const MapPlan& plan, int side);

/** The tiles two maps both have (keys), from their index's tile sets. */
std::vector<std::string> sharedTiles(const GridBits& a, const GridBits& b);

}  // namespace fs::patch
