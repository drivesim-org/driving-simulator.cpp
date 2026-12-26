// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Procedural blank-canvas / rolling-hills editor maps (`NewMapSpec`, `newMapFiles`,
 * `newMapTile`, `newMapFar`, localStorage catalog).
 *
 * Pipeline role & callers (9 source files + 4 tests):
 * - Created and managed from the New Map UI (`ui/newmap.cpp`, `ui/editor/newmap.h`), shared
 *   via `editor/mapshare.h`, and booted by `game/app.cpp` / `game/game_map.cpp` / `game/game_editor.cpp`
 *   through the exact same `MapLoader` + `TileManager` pipeline as real OpenStreetMap regions.
 *
 * Virtual file synthesis & terrain invariants:
 * - Synthesizes `map.json` (`"base": "empty"`, `nodes: 0, edges: 0`), empty 4 km road chunks,
 *   empty `net.bin.gz`, 500 m `FSB1` tiles (`101 x 101` heights at 5 m spacing, `250 x 250`
 *   landcover at 2 m spacing), and an extended `far.bin.gz` horizon mesh (`NEW_MAP_FAR = 8 km`
 *   ring with procedural distant hills up to `NEW_MAP_FAR_HILLS = 90 m`).
 * - Tile-seam continuity invariant: `newMapGround()` evaluates deterministic 3-octave smooth
 *   value noise (`520 m`, `190 m`, `70 m` wavelengths, +/- `NEW_MAP_HILLS = 18 m` around
 *   `NEW_MAP_GROUND = 120 m`) and `newMapTile()` quantizes heights onto a global 4 cm lattice
 *   from sea level (`floor(lo / 0.04)`) so adjacent tiles share bit-exact edge vertices.
 * - Editor patches for a new map are scoped under virtual region key `"new:<id>"`.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/task.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "spatial/far.h"
#include "world/loader.h"

namespace fs {

/** What a new map is. */
struct NewMapSpec {
  /** "m-" and 16 letters and digits */
  std::string id;
  std::string name;
  /** across, in km: 1, 2 or 4 */
  int size = 2;
  /** 'flat' | 'hills' */
  std::string ground = "flat";
  /** 'meadow' | 'farmland' | 'grass' */
  std::string cover = "meadow";
  /** the hills' seed */
  int seed = 1;
  /** where a free drive starts (world metres; yaw in radians, 0 north) */
  double startX = 0;
  double startZ = 0;
  double startYaw = 0;
  /** when it was made (ISO): the map's build, `meta.generated` */
  std::string created;
  // --- 2.6 lane x: any size, not square, not at (0, 0) – how wide (east–west) and deep (north–south) in km (0: `size`), and its middle (world metres) ---
  double w = 0;
  double d = 0;
  double cx = 0;
  double cz = 0;
  // --- 2.6 lane x: end ---
};

/** the localStorage keys: the list of maps, the one played, "open the editor once it is loaded" */
inline constexpr const char* NEW_MAPS_KEY = "fahrsim2.newmaps";
inline constexpr const char* NEW_MAP_ACTIVE_KEY = "fahrsim2.newmap.active";
inline constexpr const char* NEW_MAP_EDIT_KEY = "fahrsim2.newmap.edit";
/** the sizes offered (km) */
inline constexpr int NEW_MAP_SIZES[] = {1, 2, 4};
/** the height of the flat ground (and the middle of the hills), m */
inline constexpr double NEW_MAP_GROUND = 120;
/** the most the hills rise or fall from it, m */
inline constexpr double NEW_MAP_HILLS = 18;

Json newMapJson(const NewMapSpec& m);
/** False: not a map (no id, a size not offered). */
bool newMapFromJson(const Json& j, NewMapSpec& out);
/** A new map: a new id and seed, made now; the start in the middle ('middle') or near the south edge facing north ('edge'). */
NewMapSpec makeNewMap(const std::string& name, int sizeKm, const std::string& ground, const std::string& cover, const std::string& start);

/** the "region" a new map's patches are kept under on the device ("new:<id>") – and back ('': not one of a new map) */
std::string newMapRegion(const std::string& id);
std::string newMapOfRegion(const std::string& region);

/** half its side (m): the map is the square ±half round (0, 0) – (2.6 lane x) the larger half of a map that is not square */
inline double newMapHalf(const NewMapSpec& m) { return std::max(m.w > 0 ? m.w : m.size, m.d > 0 ? m.d : m.size) * 500.0; }
// --- 2.6 lane x: a map of any size and shape, anywhere: half its width and depth (m); the smallest and largest it may be (km) ---
inline double newMapHalfX(const NewMapSpec& m) { return (m.w > 0 ? m.w : m.size) * 500.0; }
inline double newMapHalfZ(const NewMapSpec& m) { return (m.d > 0 ? m.d : m.size) * 500.0; }
inline constexpr double NEW_MAP_MIN_KM = 0.5;
inline constexpr double NEW_MAP_MAX_KM = 16;
/** Is (x, z) on the map? */
inline bool onNewMap(const NewMapSpec& m, double x, double z) { return std::abs(x - m.cx) < newMapHalfX(m) && std::abs(z - m.cz) < newMapHalfZ(m); }
/** A new map of any width and depth (km, NEW_MAP_MIN_KM … NEW_MAP_MAX_KM, to the half kilometre) with its middle at (cx, cz). */
NewMapSpec makeNewMapOf(const std::string& name, double wKm, double dKm, double cx, double cz, const std::string& ground, const std::string& cover, const std::string& start);
/** Two maps made one (several players' maps merged): the first's name, ground and start, the box round both. */
NewMapSpec mergeNewMaps(const NewMapSpec& a, const NewMapSpec& b);
// --- 2.6 lane x: end ---
/** the tiles (500 m) and chunks (4 km) of the square, as grid indices */
std::vector<std::pair<int, int>> newMapTiles(const NewMapSpec& m);
std::vector<std::pair<int, int>> newMapChunks(const NewMapSpec& m);
/** The ground's height at a place (the same in every game: a function of the place and the seed). */
double newMapGround(const NewMapSpec& m, double x, double z);
/** The cover class (world/cover.h) the map is under. */
int newMapCover(const NewMapSpec& m);

/** map.json of the map: `"base": "empty"`, its meta, tiles and chunks, the start, no roads */
Json newMapIndex(const NewMapSpec& m);
/** A tile of the map (FSB1, not gzipped): its heights and cover – nothing stands on it. */
Bytes newMapTile(const NewMapSpec& m, int ix, int iz);
/**
 * 2.5.0 (lane z): the far view of the map (far.bin – world/far.h): the square's own ground, and round it, out to
 * `NEW_MAP_FAR` m, land that rises gently into hills on the horizon, under the map's cover near it and woods, fields
 * and meadows further out – the same in every game (the seed).  The land beyond the square is only seen: nothing can
 * be driven or built there.
 */
FarGround newMapFar(const NewMapSpec& m);
/** how far round the square the far view reaches (m), and how high its hills rise over the map's ground at most */
inline constexpr double NEW_MAP_FAR = 8000;
inline constexpr double NEW_MAP_FAR_HILLS = 90;

/** A chunk of the road network without roads, and the network of the whole map without any. */
Bytes newMapEmptyChunk();
Bytes newMapEmptyNet();

/** The files of the map as the loader reads them (map.json, the chunks, the network, the tiles). */
std::shared_ptr<MapFiles> newMapFiles(const NewMapSpec& m);
/** The tiles' fetch (render/tiles.h TileManager::fetch): ".../tiles/<key>.fsb…" made, anything else from the network. */
Task<plat::Response> newMapTileFetch(NewMapSpec m, std::string url);

// --- the device's list ---
std::vector<NewMapSpec> listNewMaps();
std::optional<NewMapSpec> newMapById(const std::string& id);
/** Keeps it (one of the same id is replaced).  False: the store is full. */
bool saveNewMap(const NewMapSpec& m);
void removeNewMap(const std::string& id);
/** The map played ('' the site's or a region's map, as the settings say) – only one that is in the list. */
std::string activeNewMap();
void setActiveNewMap(const std::string& id);
/** "Open the editor when the map is loaded" – said before the reload, taken (and forgotten) after it. */
void setEditAfterLoad(bool on);
bool takeEditAfterLoad();

}  // namespace fs
