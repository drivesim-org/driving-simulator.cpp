// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The applier: the one piece of code that says what a patch means (docs/EDITOR.md 3.5, 6.3).
 *
 * A `PatchSet` holds the patches of a map in the order they apply – those the map's index
 * lists, then the player's own – and changes the map's records as they arrive:
 *
 *   applyNet(chunk)    a chunk of the road network before the world takes it (world/loader.h patchChunk)
 *   applyTile(tile)    a tile's lists – signs, objects, trees – before it is built (render/tiles.h patchTile)
 *
 * Both are plain functions of records: the loader calls them at load time, the editor calls
 * them again on the base records of what an operation touched, a tool calls them for a whole
 * map – so the three cannot disagree.  What happened to every operation is kept as a report:
 * applied, obsolete (the map says so already), conflict (applied over a value that was neither
 * the one seen when editing nor the new one), orphaned (its target was not found – it is never
 * applied to a guess), unsupported (this game cannot do it).
 *
 * This stage handles: `set` on roads, junctions and signal controllers; `del`, `geom`, `split`, `join`, `weld`
 * and `add` of roads (patch/netops.h); `set`, `add`, `del`
 * on signs, objects, trees and parked cars; collision shapes and the switch "col" of things and walls (lane F, B3); `area` rules that are attributes of roads (zone, limit,
 * urban, lit, access); notes.  `hide` is the editor's own and changes nothing.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "patch/format.h"
#include "patch/terrain.h"  // (2.6 lane n)
#include "patch/worldrules.h"
#include "world/tilefmt.h"
#include "world/types.h"

namespace fs::patch {

class NetEdit;

enum class OpState { Pending, Applied, Obsolete, Conflict, Orphaned, Unsupported };
const char* opStateName(OpState s);

struct OpReport {
  OpState state = OpState::Pending;
  std::string why;
};

/** A patch in use. */
struct Loaded {
  std::shared_ptr<const PatchDoc> doc;
  /** one entry per operation */
  std::vector<OpReport> report;
  /** the player's own (kept on the device), not one of the map's index */
  bool mine = false;
};

/** A note of an editor at a place (`content` of kind `note`). */
struct Note {
  std::string patch;
  std::string id;
  double x = 0;
  double z = 0;
  std::string text;
  bool done = false;
  // --- 2.6 lane x: a note's kind, the thing it is about, "to myself only" (members "cat", "of", "own" of the record) ---
  /** '' a plain note | 'todo' | 'ask' | 'fix' | 'idea' (noteCats()) – the colour of its pin */
  std::string cat;
  /** the ref of the thing it is about, as a patch names it (null: a place only) */
  Json of;
  /** to myself only: kept on the device, left out of what is sent to a server or handed to somebody (patch::withoutOwnNotes) */
  bool own = false;
  // --- 2.6 lane x: end ---
};

/**
 * What a thing of a tile's list is, for whoever wants to change it again (SignPost::ed,
 * TileObject::ed, UnpackedTile::treeIds): 0 and above – its place in the list as the tile
 * holds it; -1 – not known (a sign the game put there); -2 and below – made by a patch
 * (`PatchSet::madeBy`).
 */
inline constexpr int32_t ED_UNKNOWN = -1;

// --- lane F (B3): collision (docs/EDITOR.md 5.8 "Collision") ---
/**
 * A collision shape a patch put into the world (kind 'collider'): an upright box or cylinder that the vehicles, the
 * traffic and the people on foot do not go through – on its own (an invisible barrier) or for a thing (`of`: its
 * ref, said for the editor's list; the shape stands where it was put).  Its record: x, y (none: on the ground),
 * z, yaw (radians, as a sign's), shape 'box' | 'cyl', w across, l along its yaw (a cylinder: w its diameter), h,
 * up (2.6: its foot above the ground; a shape stops only what reaches into the heights it has).
 */
struct CollShape {
  /** "<patch id>:<the add's id>" */
  std::string p;
  double x = 0;
  double y = 0;
  double z = 0;
  double yaw = 0;
  bool cyl = false;
  double w = 1;
  double l = 1;
  double h = 1.2;
  // --- 2.6 lane s ---
  /** how far above the ground its foot is (m; member "up", absent: 0 – it stands on the ground): what is lower than that passes under it, what does not reach its foot + `h`… it stands from y + up to y + up + h */
  double up = 0;
  /**
   * where the thing it was put round stood when the shape's place was last said (member "ofAt": x, z, yaw; absent:
   * the shape stands where it was put).  The applier moves and turns the shape with its thing: what `x`, `z`, `yaw`
   * are once a tile's lists are made is where it stands now.
   */
  std::vector<double> ofAt;
  // --- 2.6 lane s: end ---
  /** the ref of the thing it was put round (null: on its own) */
  Json of;
};
/** the record of a shape as an `add` writes it (rounded as the patch's places are) */
Json shapeRecord(const CollShape& s);
/** a shape from such a record (members it does not have stay as `into` has them) */
void shapeFrom(const Json& v, CollShape& into);
/** Is a `set`'s `v` only the switch of collision ("col": 0 none, 1 as usual)? */
bool collisionOnly(const Json& v);

/** What the patches say of a tile's collisions (made with its lists – PatchSet::applyLists). */
struct TileCollision {
  std::vector<CollShape> shapes;
  /** the things of the tile's lists without collision, by their `ed` (SignPost::ed, TileObject::ed, treeIds, carIds) */
  std::unordered_set<int32_t> signs, objects, trees, cars;
  /** the tile's own walls (`collSeg`) switched off – or on again –, in the order of the operations (found when the tile's walls are known) */
  struct Wall {
    Ref ref;
    bool on = false;
    int patch = 0;
    int op = 0;
  };
  std::vector<Wall> walls;
  bool empty() const { return shapes.empty() && signs.empty() && objects.empty() && trees.empty() && cars.empty() && walls.empty(); }
};
// --- lane F (B3): end ---

class PatchSet {
 public:
  /** the build of the map they are applied to (meta.generated): refs made on it are taken by their numbers */
  std::string generated;
  std::vector<Loaded> patches;

  /** Adds a patch at the end of the order; one of the same id is replaced in its place. */
  void add(std::shared_ptr<const PatchDoc> doc, bool mine = false);
  bool remove(const std::string& id);
  const Loaded* byId(const std::string& id) const;
  bool empty() const { return patches.empty(); }
  /** counts up with every change of the list */
  uint64_t version = 0;
  // --- editor S2 ---
  /** the roads (by their number in this build) a patch changed so far – for who keeps something of them beside the world (world/routeoverlay.h) */
  std::unordered_set<int> netTouched;
  /**
   * R1: the roads whose picture a patch changed (its lanes, widths, pavements … – `roadMemberShows`), with the
   * record each had in the map's own files: what the tiles' baked meshes show of it
   */
  std::unordered_map<int, EdgeJson> netBase;
  // --- editor S2: end ---
  // --- lane H (N7): tapers across chunks ---
  /**
   * The roads a world rule tapered at a joint of a chunk just read whose other end lies in another chunk – their
   * records as that chunk has them now.  The world may hold the copy of the other chunk, read before, without the
   * taper: whoever keeps the world puts these in (watchLateTapers, Editor::regenNet) and takes them out of here.
   */
  std::unordered_map<int, EdgeJson> taperLate;
  /** … and a loader is watched for them (patch/attach.h watchLateTapers) */
  bool tapersWatched = false;
  // --- lane H: end ---
  // --- lane A (R2): structural changes of the network (patch/netops.h) ---
  /** the map's numbers of roads and junctions (MapIndexJson.edges, nodes): the first number a road / junction a patch makes gets (-1: not known – nothing is made) */
  int firstEdge = -1;
  int firstNode = -1;
  /** the roads patches took away (also the second of two made one), with the records the map's files have of them: what the tiles' pictures show */
  std::unordered_map<int, EdgeJson> netGone;
  /** The number of a road or junction ('edge' | 'node') a patch made – its ref's `p` ("<patch id>:<op id>", a new road's ends "….a", "….b") –; -1: none such. */
  int madeNet(const std::string& kind, const std::string& p);
  /** … and back: the ref of the road or junction of that number a patch made (empty: one of the map's own, or none) */
  Ref madeNetRef(const std::string& kind, int n);
  // --- lane A (R2): end ---

  /** A chunk of the road network, changed in place (`key`: which one, "42_50" – so that a target missing from its own chunk is known to be missing). */
  void applyNet(WorldChunkJson& chunk, const std::string& key = "");
  /** A tile as it was read: its signs, objects and trees, changed in place (and given their `ed`). */
  void applyTile(UnpackedTile& tile);
  /**
   * The same on plain lists (the editor applies to the base lists it keeps): `trees` has x, y, z,
   * height, kind per tree and `treeIds` one number each; `ground(x, z)` is the terrain's height.
   */
  void applyLists(const std::string& key, double cx, double cz, double size, std::vector<SignPost>& signs, std::vector<TileObject>& objects, std::vector<float>& trees,
                  std::vector<int32_t>& treeIds, const std::function<double(double x, double z)>& ground,
                  // (lane B) the cars parked there (kind 'parked': x, y, z, yaw, model, colour) and one number each; null: the tile has none to change
                  std::vector<ParkedCar>* cars = nullptr, std::vector<int32_t>* carIds = nullptr);

  // --- lane B (signs): the game's own signs ---
  /**
   * The posts the game adds to a tile itself (signs.json.gz – world/extrasigns.h mergeInto): put into the
   * tile's list of posts before the operations are applied, so that a patch can change them, take them away,
   * and change the plates of a post of the tile that the game gives other plates.  Null: the game adds none.
   */
  std::function<void(const std::string& key, std::vector<SignPost>& signs)> gameSigns;
  /**
   * `hide` ("delete for now", docs/EDITOR.md 4.7) takes the things of the tiles' lists away as `del` does – in
   * the editor, which sets this; a game leaves it off, and a hidden thing is there.  (Set before the tiles are read,
   * or followed by making the tiles anew.)
   */
  bool hiding = false;
  // --- end lane B ---
  // --- lane H (N7): world rules (patch/worldrules.h) ---
  /** The world rules in force: those of the patches in their order, without those a later operation took away. */
  const WorldRules& rules();
  /** The world the lamps of a tile are laid along when a rule says another spacing (null, or none: they stay as the map has them). */
  std::function<const World*()> rulesWorld;
  // --- lane H: end ---
  // --- 2.6 lane s ---
  /**
   * The parked cars of a tile where patches laid, changed or took away a road's parking strip (editor/tools/parking.h
   * stripCarsIntoTile – whoever keeps the world sets this; null: the cars stay as the map has them).  Asked when a
   * tile's lists are made, before the patches' own operations on single cars; `carIds` as `applyLists` numbers them.
   */
  std::function<void(double cx, double cz, double size, const std::vector<SignPost>& signs, const std::vector<TileObject>& objects, std::vector<ParkedCar>& cars, std::vector<int32_t>& carIds)> stripCars;
  // --- 2.6 lane s: end ---
  // --- 2.6 lane n ---
  /**
   * The roads whose "lit" a patch changed (an edge's `f` / `f&16`, an area's rule `lit`), with the record each had
   * in the map's own files: the map's build put street lamps along a lit street, none along the others.
   */
  std::unordered_map<int, EdgeJson> streetBase;
  /**
   * The lamps and trees of a tile along the roads patches changed (editor/tools/streetthings.h streetThingsIntoTile –
   * whoever keeps the world sets this; null: they stay as the map has them).  Asked when a tile's lists are made,
   * before the patches' own operations on single things; `treeIds` as `applyLists` numbers them.
   */
  std::function<void(double cx, double cz, double size, std::vector<TileObject>& objects, std::vector<float>& trees, std::vector<int32_t>& treeIds)> streetThings;
  /** Every change of heights of the patches (their `raster` operations that can be read), in their order – for who shows the ground where no tile is loaded (the far view: game/farfollow.h). */
  void eachHeights(const std::function<void(const HeightPatch& p)>& each);
  // --- lane n: end ---
  // --- lane F (B3): collision ---
  /** What the patches say of the collisions of a tile (by its key) as its lists were last made; null: nothing. */
  const TileCollision* collision(const std::string& key) const;
  // --- lane F (B3): end ---

  /** The ref of a thing a patch made, from its `ed` (-2 and below); an empty ref for anything else. */
  Ref madeBy(int32_t ed) const;

  std::vector<Note> notes() const;
  /** The report as lines of text: one per operation that is not simply applied, and the sums. */
  std::string reportText() const;
  /** how many operations are in that state (over all patches) */
  int count(OpState s) const;
  /** Forget what happened so far (before the map is loaded anew). */
  void resetReport();

 private:
  struct At {
    int patch = 0;
    int op = 0;
  };
  /** the operations on things of tiles, by the tile they act in; those on the network; the areas – made when first asked after a change */
  std::unordered_map<std::string, std::vector<At>> byTile_;
  std::vector<At> net_;
  std::vector<At> areas_;
  /** what patches made: "<patch id>:<op id>", by -(ed + 2) */
  std::vector<std::string> made_;
  std::unordered_map<std::string, int32_t> madeEd_;
  uint64_t indexed_ = ~0ull;

  void index();
  // --- lane H (N7) ---
  WorldRules rules_;
  TaperSeen taperSeen_;
  // --- 2.6.x roads --- (the ground's cover class of the tile whose lists are read – the wood edges' rule; -1 outside it)
  std::function<int(double x, double z)> tileCover_;
  // --- roads: end ---
  /** what applyNet did before the world rules came (the patches' operations on the network) */
  void applyNetOps(WorldChunkJson& chunk, const std::string& key);
  // --- lane H: end ---
  // --- lane C (R5): the changes of heights, by the tile they are of (patch/terrain.h) ---
  std::unordered_map<std::string, std::vector<At>> raster_;
  /** the tile's heights changed by them (and the things standing on its ground with them); the file's kept behind */
  void applyHeights(UnpackedTile& tile, const std::string& key, std::vector<float>* trees);
  // --- lane C (R5): end ---
  // --- lane F (B3) ---
  std::unordered_map<std::string, TileCollision> coll_;
  // --- lane F (B3): end ---
  // --- lane A (R2) ---
  /** "e:<p>" / "n:<p>" → the number a patch's road / junction gets (made by `index`) */
  std::unordered_map<std::string, int> netMadeIds_;
  void numberNet();
  /** a structural operation on a chunk's records (patch/netops.cpp); `edgeOf` / `nodeOf`: a ref's number (-1: not known here) */
  void applyStructure(NetEdit& ne, const At& at, const PatchDoc& d, const Op& o, bool here, const std::function<int(const Ref&)>& edgeOf, const std::function<int(const Ref&)>& nodeOf);
  // --- lane A (R2): end ---
  int32_t edOf(const std::string& p);
  bool onBase(const PatchDoc& d) const;
  void mark(const At& a, OpState s, const std::string& why = "");
};

}  // namespace fs::patch
