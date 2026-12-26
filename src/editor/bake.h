// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.3 (T1, docs/EDITOR.md 1 principle 3 "overlay first, bake second", 3.5, 3.6; docs/BAKE.md): patches baked into
 * a **modified part** of the map (world/mappart.h) – what a game shows with the patches as an overlay, written into
 * tiles, chunks and the net, so that players get it without regenerating anything at load.
 *
 * The bake is not a second implementation of the patch: it opens the map as the game opens it (`BakeWorld`: the
 * loader with `PatchSet::applyNet` on every chunk, the tile manager with `PatchSet::applyTile`, the editor's core
 * for the roads made anew at load – `Editor::roadsCame`, `RoadRegen` – and for the baked things taken away –
 * `maskBaked`), lets everything a patch touches arrive, and writes down what the game then has:
 *
 *   chunks   the records `applyNet` made of every chunk that changed  → "w/<cx>_<cz>.json.gz"
 *   tiles    signs, objects, trees, parked cars as the lists are now; the triangles of ground, paint, structures and
 *            buildings as they are drawn now (the masked index of the baked meshes, the meshes made anew appended);
 *            the collision rings without the buildings deleted, the cars' walls as `patchCarWalls` makes them; the
 *            height and cover rasters as `applyTile` left them                           → "<ix>_<iz>" (.fsb)
 *   net      the planner's values of the roads that changed (way kinds, speeds, classes – as the map's build works
 *            them out, tools/build-graph.ts) as a diff over the map's net (world/netdiff.h) → "net.bin.gz"
 *
 * Stage 1 bakes: attributes and structure of roads and junctions, signal programmes, the lists, areas' road rules,
 * cover and parking, rasters as far as the applier makes them, masks (buildings, paint and paths deleted), the roads
 * made anew; (2.4.0) buildings changed and new; (N6) their facade details, pictures and collision switches, the far
 * view round the tiles written; (N6, rails) tracks, stops, lines and their timetables – the region's files as
 * `patch::applyTransit` makes them ("rails.json.gz", "stops.json.gz", "lines.json.gz", "timetable.json.gz" in the
 * part), the tracks drawn anew into the tiles' "struct" and the map's that went masked out of it.  What it cannot bake stays an overlay patch beside the part (`BakeResult::rest`):
 * a house with a picture whose asset cannot go into the part, collision shapes and the switches of things other than
 * buildings (the tile format has no record of them), services, game content (notes, prices, routes, works sites), world rules, `hide`, the areas'
 * rules that are asked by place (traffic, people) – and every operation the applier did not apply (orphaned,
 * unsupported): the game would not either.
 */
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/task.h"
#include "patch/apply.h"
#include "patch/busedit.h"
#include "patch/format.h"
#include "patch/transit.h"
#include "spatial/far.h"
#include "world/loader.h"
#include "world/mappart.h"

namespace fs {
class TileManager;
struct LoadedTile;
class NetIndex;
class RouteOverlay;
class LaneGraph;
}  // namespace fs

namespace fs::ed {

class Editor;
class RailPicture;

/**
 * A map opened as the game opens it – headless, with these patches as the overlay (none: as its files are, with its
 * part): what fs_bake reads the patched world from, and what the proof of a bake compares.
 */
class BakeWorld {
 public:
  ~BakeWorld();
  std::shared_ptr<MapLoader> map;
  std::shared_ptr<patch::PatchSet> set;
  std::unique_ptr<TileManager> tiles;
  std::unique_ptr<Editor> editor;
  /** the chunks `applyNet` changed, as it made them (JSON text), by key */
  std::map<std::string, std::string> chunkNow;
  /**
   * (N6, rails) the map's tracks, stops, lines and timetables (read with its part) and what the patches make of them
   * (patch/transit.h) – `readTransit`; the tracks' picture in the tiles as the game draws it (editor/tools/railpicture.h:
   * the pieces drawn anew as each tile's overlay "rails", the map's that went masked out of its "struct") – `drawTransit`
   */
  patch::TransitBase transitBase;
  patch::TransitResult transit;
  std::unique_ptr<RailPicture> railPicture;
  /** the files as the game builds its trams from them: what the patches made, else the map's */
  const std::vector<RailJson>* railsNow() const;
  const StopsJson* stopsNow() const;
  const LinesJson* linesNow() const;
  const TimetableJson* timetableNow() const;

  /**
   * Opens the map of `files` (its index's part chosen as `MapLoader::open` chooses it) with `patches` in this order
   * (not those the map's index lists: a bake is of the patches it is given).
   */
  static Task<std::shared_ptr<BakeWorld>> open(std::shared_ptr<MapFiles> files, std::vector<std::shared_ptr<const patch::PatchDoc>> patches);
  /** The network within `radius` of a place, loaded (the roads made anew are meshed as it arrives). */
  Task<void> loadAround(double x, double z, double radius);
  /** One tile loaded alone (the one before goes); null: the map has no such tile, or it does not come. */
  Task<LoadedTile*> loadTile(std::string key);
  /** the tile's file as it is read (with the part) */
  Task<std::optional<Bytes>> tileFile(std::string key);
  /** (N6, rails) the map's transit files read and the patches' operations on them applied (`transit`) */
  Task<void> readTransit();
  /**
   * (N6, rails) the tracks' picture put into the tiles as they come (after `readTransit`, with the network round the
   * tracks loaded: whether a piece runs in a road decides its bed); the ground under the bridges' piers is read from
   * the tiles the pieces cross first
   */
  Task<void> drawTransit();
  /** (N6, rails) the box (minX, minZ, maxX, maxZ) of the tracks drawn anew and of those taken away (empty: none) */
  std::vector<double> transitBox() const;
  // --- 2.6.x roads: the city buses' lines baked (docs/BAKE.md "The city buses' lines") ---
  /**
   * The map's bus lines (buslines.json.gz, with its part) and what the patches' operations of kind `busline` make of
   * them, routed as the game routes them (game/game_busedit.cpp): over the loaded world's roads where it is loaded,
   * else over the whole map's network (net.bin.gz) with the roads patches changed followed (`RouteOverlay`).  After
   * `readTransit` (the stop places as the patches have them) and `loadAround`.
   */
  Task<void> readBuses();
  patch::BusBase busBase;
  patch::BusResult buses;
  /** how many stop places the map's own stops file has (what the lines' file counts on) */
  int busPlaces = 0;
  /** the lines as the game runs them: what the patches made (the map's build and places written in), else the map's */
  std::shared_ptr<const BusLinesJson> busLinesNow() const;
  /** the timetable as the game reads it: the trams' (timetableNow) with the buses of the lines' headways in it */
  std::shared_ptr<const TimetableJson> timetableWithBuses() const;
  std::shared_ptr<NetIndex> busNet;
  std::unique_ptr<RouteOverlay> busOverlay;
  std::unique_ptr<LaneGraph> busLanes;
  std::unique_ptr<RouteGraph> busGraph;
  // --- roads: end ---
};

/**
 * 2.4 (N6): the far view (far.bin.gz, world/far.h) round some tiles worked out anew, as tools/build-far.ts works it out
 * from the map's tiles: the height and cover of every point in them, and how tall the buildings round it are (their
 * corners more than 2 m above the ground, each counted for the point it is nearest to).  `points`: those within half a
 * cell of the tiles `around` (in a tile of the map); `needs`: every tile that counts for them.  Each such tile is given
 * by `tile` (its header, heights, cover, and the corners of its buildings that are drawn – tile units).
 */
struct FarWork {
  FarWork(const FarGround& far, const TileGrid& grid, const std::vector<std::string>& around);
  const FarGround& f;
  TileGrid g;
  std::set<size_t> points;
  std::set<std::string> needs;
  std::map<size_t, double> height;
  std::map<size_t, int> cover;
  std::map<size_t, std::pair<uint32_t, double>> built;
  void tile(const TileHeader& header, const std::vector<double>& hgt, const std::vector<double>& cov, const std::vector<double>& corners);
  /** the points worked out written into a far view (of the same grid): how many values changed */
  size_t into(FarGround& out) const;
  /** the points as lines of text (the proof) – those worked out, or those of `file` – where every tile that counts for one is in `loaded` */
  std::vector<std::string> lines(const FarGround* file, const std::set<std::string>& loaded) const;
  uint16_t quantised(double height) const;
  uint8_t buildingsAt(size_t point) const;
};

/** The tiles a box (minX, minZ, maxX, maxZ) reaches into, by key. */
std::vector<std::string> tilesInBox(const TileGrid& grid, const std::vector<double>& box);

/**
 * A loaded tile as a file: its file (`file`) with what the game has of it now written in.  Null: nothing of it differs
 * from its file.  `why`: what could not be written (a layer made anew that a tile's file cannot hold).
 */
// (2.6 lane n: `roads` – the roads made anew, for the walls of the hedges in their medians; null: the tile's walls as they are)
std::optional<Bytes> bakedTile(const LoadedTile& tile, const Bytes& file, const patch::PatchSet& set, std::string* why = nullptr, const class RoadRegen* roads = nullptr);

/** An operation's place in its patch, for the report. */
struct BakeOp {
  std::string patch;
  size_t op = 0;
  std::string what;
  std::string why;
};

struct BakeOptions {
  /** the part's number and file (in the map's folder) */
  int n = 1;
  std::string file;
  std::string title;
  /** the type of the part ('modified'; 'unstable' for a test build) */
  std::string type = "modified";
};

struct BakeResult {
  bool ok = false;
  /** what went wrong (ok false) */
  std::string error;
  /** the part: its files (manifest first) and its entry for the map's index */
  std::vector<TarFile> files;
  PartEntry entry;
  BakeInfo info;
  /** what is left as an overlay, one document per patch that has any (ids "<id>-rest") */
  std::vector<std::shared_ptr<patch::PatchDoc>> rest;
  /** the operations baked, and those left (with the reason) */
  std::vector<BakeOp> baked, left;
  /** the tiles and chunks it holds that the bake wrote (beside those taken over from the part it was baked over) */
  std::vector<std::string> tilesWritten, chunksWritten;
  bool netDiff = false;
  /** (N6) how many values of the far view's points the part changed (its far.bin.gz: 0 none written) */
  size_t farChanged = 0;
  /** (N6, rails) the transit files the part holds anew ("rails.json.gz", "stops.json.gz", "lines.json.gz", "timetable.json.gz") */
  std::vector<std::string> transitWritten;
  /** the box (minX, minZ, maxX, maxZ) the bake looked at: where the patches act and the tracks they draw or take away (empty: none) */
  std::vector<double> box;
  /** notes for the admin (one line each) */
  std::vector<std::string> notes;
  /** the part as a tar */
  Bytes tar() const { return writeTar(files); }
};

/** Patches baked into a part over the map of `files` (and its part, if its index lists one: the new part holds it too). */
Task<BakeResult> bake(std::shared_ptr<MapFiles> files, std::vector<std::shared_ptr<const patch::PatchDoc>> patches, BakeOptions options);

/**
 * Which operations of a patch stage 1 bakes: `baked` gets those (an area's rules asked by place and a thing's
 * collision switch split off), `rest` the others; `restIndex`/`bakedIndex`: each one's place in `doc`.
 */
void splitForBake(const patch::PatchDoc& doc, patch::PatchDoc& baked, std::vector<size_t>& bakedIndex, patch::PatchDoc& rest, std::vector<size_t>& restIndex,
                  std::vector<std::string>& restWhy);

/** The map of `files` with the part a bake made listed in its index (`parts`, the entry replacing one of the same number) and its tar beside it – as the admin publishes it. */
std::shared_ptr<MapFiles> filesWithPart(std::shared_ptr<MapFiles> files, const BakeResult& result);

/** The box (minX, minZ, maxX, maxZ) the operations of these patches act in (empty: none has a place). */
std::vector<double> patchesBox(const std::vector<std::shared_ptr<const patch::PatchDoc>>& patches);

// --- the proof: the same world ---

/** What a player gets of a map at some places – the network, the tiles' lists, triangles and rasters – as lines of text. */
struct WorldShot {
  std::vector<std::string> net;
  std::map<std::string, std::vector<std::string>> tiles;
  /** (N6) the far view's points round `farAround` */
  std::vector<std::string> far;
  /** (N6, rails) the tracks, stop places, lines and timetables the game builds its trams from – a line per entry */
  std::vector<std::string> transit;
};
/** Where a shot's far view comes from (N6): none; the tiles as the game has them (what a bake would write); the map's far.bin.gz. */
enum class FarFrom { None, Tiles, File };
/**
 * The shot of an opened map: the roads and junctions loaded, and the tiles `keys` (each loaded alone); (N6) the far
 * view's points round the tiles `farAround`, as `far` says.
 */
Task<WorldShot> shootWorld(BakeWorld& w, std::vector<std::string> keys, std::vector<std::string> farAround = {}, FarFrom far = FarFrom::None);
/** The lines in which two shots differ ("" when they are the same), at most `max` of them. */
std::string shotDiff(const WorldShot& a, const WorldShot& b, size_t max = 20);
/**
 * The proof of a bake: the map of `files` with `patches` as the overlay, and the same map with the part `result` made
 * and only what was left (`result.rest`) as the overlay, are the same world where the patches act – the network round
 * them, the lists, triangles, collisions and rasters of every tile the part holds and of the tiles round them.  ""
 * when they are; else the differences (`shots`: how many tiles were compared).
 */
Task<std::string> proveBake(std::shared_ptr<MapFiles> files, std::vector<std::shared_ptr<const patch::PatchDoc>> patches, const BakeResult& result, size_t* shots = nullptr);

}  // namespace fs::ed
