// SPDX-License-Identifier: AGPL-3.0-only
/**
 * World-wide rules (docs/EDITOR.md 3.3 `rule`, 5.8 "World-wide rules"; slice N7, lane H): the numbers the map's
 * build and the game take when nothing is mapped – how far the grass keeps from a road, how long the taper is where
 * a road gets fewer lanes, how high a kerb is, how wide a pavement, how far apart the street lamps stand, how fast
 * one may drive in and out of town – changed for the whole map or for a part of it:
 *
 *   {"op":"rule","id":"4","k":"gen.kerb","v":0.15,"in":{"cls":[11,12],"urban":1,"area":"<patch id>:<area id>"}}
 *
 * `in` is where it holds (each member optional – none: everywhere): the roads of these classes, only in town (1) or
 * only out of town (0), only inside an area of a patch (`area`, 5.7).  The later rule wins where two hold (the
 * order of the patches, then of the operations).  A rule is taken away by `{"op":"del","t":{"k":"rule","p":…}}`.
 *
 * A rule changes only what the map has as it would have it when nothing is mapped – the "usual" value of the
 * road's class (a limit of 50 on a residential street in town, a pavement of 1.8 m …): a road whose limit is
 * signed otherwise, a pavement mapped with its width, a lowered kerb, stay as they are.  (The map does not say
 * whether a value was mapped or taken as the usual one: a road mapped with exactly the usual value is treated as
 * usual.)  With no rule nothing changes at all.
 *
 * Where it acts:
 *
 *   limit          the roads' records (`mf`, `mb`): lanes, the rule monitor, traffic, navigation follow
 *   gen.kerb       the raised kerbs' height (RoadSideJson::kh) – the physics' kerb and the picture
 *   gen.walk       the pavements' width (`sl`, `sr`)
 *   gen.taper      where a road meets one of another width at a joint (3 lanes → 2): how long the change is (`ca`, `cb`)
 *   gen.verge      the strip of verge between a road without a pavement and the grass (the picture only)
 *   gen.vergeWalk  … behind a pavement
 *   gen.lamps      the spacing of the street lamps on lit streets in town (the tiles' lists)
 *   gen.signH      (2.6) the height of the map's sign posts beside the roads (the tiles' lists)
 *
 * The records are changed by the applier when a chunk of the network is read (`applyRulesNet`, before the patches'
 * own operations on single roads – which therefore win); a road whose picture a rule changes is kept in
 * `PatchSet::netBase` and meshed anew as any road an editor changed (docs/EDITOR.md 4.9); the lamps of a tile are
 * laid anew when its lists are read (`relayLamps`), along the roads the world has then.
 *
 * (New in 2.3: there is no file of the original that this translates.  The usual values are those of
 * ts:tools/mapgen/roads.ts, roadmesh.ts, objects.ts and src/world/world.ts computeJunctionCuts.)
 */
#pragma once

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "patch/format.h"
#include "world/tilefmt.h"
#include "world/types.h"

namespace fs {
class World;
struct Edge;
}  // namespace fs

namespace fs::patch {

/** What a rule is: its key, the range a value may have, its unit ('kmh' | 'm'), whether it shows in the roads' picture or in the tiles' lists. */
struct RuleDef {
  const char* key;
  double min;
  double max;
  double step;
  const char* unit;
  /** the roads it changes are meshed anew (their picture changes) */
  bool shows;
  /** it changes the tiles' lists (lamps) */
  bool lists;
};

/** Every rule this game knows, in the order the sheet shows them. */
const std::vector<RuleDef>& ruleDefs();
/** … one by its key (null: not known). */
const RuleDef* ruleDef(std::string_view key);

/** The usual value of a rule for a road of class `cls` (in town or not): what the map takes when nothing is mapped. */
double ruleUsual(std::string_view key, int cls, bool urban);

/** Where a rule holds (each part optional). */
struct RuleScope {
  /** the roads' classes (world/types.h RoadClass); empty: every class */
  std::vector<int> cls;
  /** 1 only in town (EF_URBAN), 0 only out of town, -1 both */
  int urban = -1;
  /** inside the area of a patch ("<patch id>:<area id>"; '' everywhere) */
  std::string area;
  /** … its outline (x, z, …), found when the rules are made */
  std::vector<double> ring;

  bool everywhere() const { return cls.empty() && urban < 0 && area.empty(); }
  /** Does it hold for a road of class `cls`, in town or not, whose middle is (x, z)? */
  bool holds(int cls, bool urban, double x, double z) const;
};
/** … as a rule's member `in` (null: everywhere) and back */
Json scopeJson(const RuleScope& s);
RuleScope scopeFrom(const Json& in);

/** One rule in force. */
struct WorldRule {
  /** "<patch id>:<its id>" (how a `del` names it) */
  std::string p;
  std::string key;
  double v = 0;
  RuleScope in;
  /** of one of the player's own patches (or of the work in progress) */
  bool mine = false;
};

/** The rules of a set of patches (made by PatchSet when its list changed – PatchSet::rules()). */
class WorldRules {
 public:
  std::vector<WorldRule> list;

  bool empty() const { return list.empty(); }
  bool has(std::string_view key) const;
  /** The value of the last rule of that key that holds for the road (class, in town, its middle); none: no rule holds. */
  std::optional<double> at(std::string_view key, int cls, bool urban, double x, double z) const;
  /** … or the usual value */
  double value(std::string_view key, int cls, bool urban, double x, double z) const;
};

/**
 * The rules on a chunk of the network as it was read (before the patches' own operations on it): the records of the
 * roads they reach are changed; the roads whose picture changes are put into `netBase` (their records as read) and
 * every road changed into `touched`.  Returns how many roads were changed.
 */
/**
 * The tapers decided at joints so far (`applyRulesNet`), by road and end (number × 2, +1 the end b): the cut there.  A
 * road is in the chunk of each of its ends – the copy in the chunk that does not hold the joint takes the cut from
 * here when that chunk is read later.  Forgotten when the patches change.
 */
struct TaperSeen {
  std::unordered_map<long long, double> cut;
};

/**
 * `seen`: the tapers decided before (read, and written for the joints of this chunk); `late`: the roads this chunk
 * tapered whose other end lies in another chunk – the world may hold that chunk's copy of them, without the taper.
 */
int applyRulesNet(const WorldRules& rules, WorldChunkJson& chunk, std::unordered_map<int, EdgeJson>& netBase, std::unordered_set<int>& touched,
                  TaperSeen* seen = nullptr, std::vector<int>* late = nullptr);

/** Where the map's build puts the lamps of a lit street (ts:tools/mapgen/objects.ts addLamps), `spacing` metres apart, between the cuts `cutA`, `cutB`: x, y, z, yaw of each. */
std::vector<std::array<double, 4>> lampPlaces(const World& w, const Edge& e, double spacing, double cutA, double cutB);
/** Does the map's build put lamps along this road at all (lit, in town, a street, no bridge, no tunnel)? */
bool lampsAlong(const Edge& e);

/**
 * The lamps of a tile's list (its key, middle and size) laid anew where a rule says another spacing: the map's lamps
 * of each such road (those standing where the build put them, `ed` 0 and above) go, the road's lamps at the rule's
 * spacing come (`ed` ED_UNKNOWN).  `base`: the records of roads whose cuts patches changed (PatchSet::netBase) – the
 * build placed the lamps by those.  Returns how many lamps came.
 */
int relayLamps(const WorldRules& rules, const World& w, const std::unordered_map<int, EdgeJson>& base, double cx, double cz, double size, std::vector<TileObject>& objects);

// --- 2.6 lane x: the world rule "gen.signH" – how high the map's sign posts stand (docs/EDITOR.md 4.13) ---
/** the height a post has where the map says none in particular (ts:tools/mapgen/objects.ts), and how far from a road a post is still that road's (m) */
inline constexpr double USUAL_SIGN_HEIGHT = 2.2;
inline constexpr double SIGN_ROAD_REACH = 20;
/**
 * The sign posts of a tile's list as the rule "gen.signH" has them: every post of the map's own (`ed` 0 and above)
 * that stands within 20 m of a driven road the rule holds for gets the rule's height (1.2 … 4.5 m) – its plates,
 * the lower edge of the lowest, stand that high above the ground.  Called when a tile's lists are read, before the
 * patches' own operations (a height set by hand wins).  Returns how many posts changed.
 */
int relaySigns(const WorldRules& rules, const World& w, std::vector<SignPost>& signs);
// --- 2.6 lane x: end ---
// --- 2.6.x roads: trees at wood edges (gen.woodEdge) ---
/** how deep a wood's edge is: a tree of the wood with ground of another kind this near (m) */
inline constexpr double WOOD_EDGE_DEPTH = 15;
/**
 * The trees of a tile's list (`trees`: x, y, z, height, kind each; `treeIds` beside them) that stand at the edge of a
 * wood – in the cover class forest (`cover`: the tile's raster, -1 outside it) with ground of another class within
 * WOOD_EDGE_DEPTH – thinned or made denser as the rule `gen.woodEdge` says where they stand (a share of the map's:
 * below 1 a tree stays by a fixed draw of its place, above 1 some get a younger neighbour 3 … 5 m away, on the wood's
 * or the open ground's side, standing on `ground`; those are not editable one by one: id −1).  A wood edge counts as
 * out of town and of no road class.  Called when a tile's lists are read, before the patches' operations.  Returns
 * how many trees went or came.
 */
int relayWoodEdges(const WorldRules& rules, const std::function<int(double x, double z)>& cover, double cx, double cz, double size, std::vector<float>& trees,
                   std::vector<int32_t>& treeIds, const std::function<double(double x, double z)>& ground);
/** Is (x, z) at a wood's edge (as relayWoodEdges takes it)? */
bool atWoodEdge(const std::function<int(double x, double z)>& cover, double x, double z);
// --- roads: end ---

/** A place where a rule changes something: the road (or one of the two roads at a joint), where to mark it, the value now and with the rule. */
struct RulePlace {
  int edge = -1;
  double x = 0;
  double z = 0;
  double was = 0;
  double now = 0;
};

/**
 * What a rule as it would be (`r` – added after those in force, `rules`) changes in the loaded world: one place per
 * road (a joint for the taper) whose value it changes.  With `reach`: every road it may reach whatever its value –
 * what has to be made anew when such a rule comes or goes.
 */
std::vector<RulePlace> ruleEffect(const World& w, const WorldRules& rules, const WorldRule& r, bool reach = false);

}  // namespace fs::patch
