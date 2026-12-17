// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Validation (docs/EDITOR.md 4.8 "validation", slice R6; lane D): what is wrong with the roads, the signs and the
 * things of the loaded map pieces – pavements that lie on a carriageway or on each other, roads on top of each
 * other, kerbs and pavements that do not meet where a road goes on, lanes that do not fill their carriageway or do
 * not fit in it, signs that contradict the road they stand at (a limit, a zone, a one-way street, a junction's right
 * of way), roads that end just short of another, junctions that cannot be left, bus stops off their road, things
 * standing in a lane – each a finding with where it is and the fixes that can be offered.
 *
 * A fix is a step of ordinary operations made through Editor::apply, the door every tool uses: it is in force at
 * once, shows in the world as a change by hand would, and is undone as one.  "Fix all" makes one step of the first
 * fix of every finding given whose fix is unambiguous (`Finding::sure`).
 *
 * The checks run on what is loaded and only on what changed: every road, junction and tile has a fingerprint of
 * what a check reads of it; a road whose fingerprint changed is checked anew with its neighbours, the junctions near
 * it and the tiles under it (the signs there read it) – a step, a piece of the map that came or went.  `update`
 * works through that in slices of a given time.
 */
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "editor/editor.h"

namespace fs::ed {

struct Finding {
  /**
   * 'walkOverRoad' | 'walkOverWalk' | 'roadsOnTop' | 'kerbJump' | 'walkGap' | 'roadNarrow' | 'lanesWide' |
   * 'limitSign' | 'zoneSign' | 'noEntrySign' | 'arrowSign' | 'priorityMissing' | 'priorityWrong' | 'dangling' |
   * 'noWayOut' | 'noTurn' | 'stopOff' | 'inLane' | 'groundOverRoad' (lane C, R5) | (2.6 lane x) 'anchorGone' |
   * 'stacked' | 'thingsOverlap' | 'modelMissing' | 'pictureMissing' | 'orphanOp' (an operation the applier could not
   * place: `tile` is its patch's id, `index` its place in the patch) | (2.6 lane x, second pass) 'cornersCross' |
   * 'buildingInRoad' | 'signalConflict' | 'signalNeverGreen' | 'routePlaceGone' | 'lessonRouteGone' |
   * 'lessonYardGone' | 'areaPictureMissing' | 'doorBlocked' (findingKinds(); its text: "ed.find.<kind>")
   */
  std::string kind;
  /** what it is about, the same for as long as it is there (to keep a row when the list is made anew) */
  std::string id;
  /** where it is */
  double x = 0;
  double z = 0;
  /** the road it is of (-1: none), the other road it is with (-1), the junction (-1) */
  int edge = -1;
  int other = -1;
  int node = -1;
  /** a side of the road (+1 left of a → b, -1 right; 0 none), and that of the other road */
  int side = 0;
  int otherSide = 0;
  /** a thing of a tile's list it is about: 'sign' | 'object' ('' none), its tile, its place in the list now and its `ed` */
  std::string thing;
  std::string tile;
  size_t index = 0;
  int32_t ed = -1;
  /** a junction's arm (-1: none); a plate of a sign (-1) and its code; an object's kind */
  int arm = -1;
  int plate = -1;
  std::string code;
  /** numbers: what is said (a sign's limit, a width, a distance) and what it should be */
  double n = 0;
  double m = 0;
  /** a place a fix moves the thing to */
  double toX = 0;
  double toZ = 0;
  /** the names of the roads (their name, else their number) */
  std::string road;
  std::string otherRoad;
  /** the fixes there are, the one-tap fix first ('narrowWalk' | 'dropWalk' | 'shareWalks' | 'delRoad' | 'matchWidth' | 'carryWalk' | 'shareLanes' | 'widen' | 'signToRoad' | 'roadToSign' | 'delPlate' | 'turnSign' | 'swapArrow' | 'prioritySigns' | 'weld' | 'joinRoad' | 'twoWay' | 'allowTurns' | 'moveStop' | 'moveOut' | 'delThing' | 'sinkGround'; text "ed.fix.<fix>") */
  std::vector<std::string> fixes;
  /** the first fix is the one wanted without doubt: "fix all" makes it */
  bool sure = false;
  // --- 2.8.0: algorithmic repair suggestion the player can try and undo cleanly in one step ---
  /** an algorithmic suggested fix ('signalAddPhase' | 'signalSeparate' | 'trimCornerWalks' | 'extendToRoad' | 'separateRoads' | 'shiftBuilding' | 'lessonClearPlace' | 'replacePlaceholder' | 'snapToGround' | 'smoothSlope'; text "ed.fix.<suggested>") */
  std::string suggested;
  // --- 2.6 lane x (second pass) ---
  /** the signal controller it is about (-1: none) */
  int sc = -1;
  /** it has no place in the world (a lesson's route that is gone): listed near every place */
  bool anywhere = false;
  // --- 2.6 lane x: end ---
};

/** Every kind of finding, in the order the list groups them. */
const std::vector<std::string>& findingKinds();

class Validator {
 public:
  explicit Validator(const Editor& ed);

  /** (2.6 lane x) Is it the id of one of the game's own set routes?  (null: the game's are not known – a lesson's route is not checked) */
  std::function<bool(const std::string& id)> gameRoute;

  /**
   * The findings brought up to date with the loaded world: what changed is found (`rescan`: the fingerprints are
   * compared – a walk over everything loaded, cheap) and checked anew, for at most `budgetMs` (what is left waits for
   * the next call).  True: the findings changed.
   */
  bool update(double budgetMs = 1e9, bool rescan = true);
  /** is there something left to check? */
  bool busy() const { return contentDirty_ || !dirtyEdges_.empty() || !dirtyNodes_.empty() || !dirtyTiles_.empty(); }
  /** everything is checked anew (with the next update) */
  void reset();
  /** Marks the roads, junctions and tiles affected by a finding for a check on the next update (after a fix). */
  void invalidateFinding(const Finding& f);

  /** the findings, by kind and place */
  const std::vector<Finding>& all() const { return list_; }
  /** changes whenever the findings do */
  uint64_t version() const { return version_; }
  /** those within `r` metres of a place, the nearest first */
  std::vector<const Finding*> near(double x, double z, double r) const;
  /** those of a road (its own, and where it is the other one) */
  std::vector<const Finding*> ofRoad(int edge) const;
  /** those of a selected thing (a road, a junction, a sign, an object) */
  std::vector<const Finding*> ofThing(const Thing& t) const;
  const Finding* find(const std::string& id) const;

 private:
  const Editor& ed_;
  struct Memo {
    uint64_t fp = 0;
    double minX = 0, minZ = 0, maxX = 0, maxZ = 0;
    std::vector<Finding> found;
  };
  std::unordered_map<int, Memo> edges_, nodes_;
  std::unordered_map<std::string, Memo> tiles_;
  std::deque<int> dirtyEdges_, dirtyNodes_;
  std::deque<std::string> dirtyTiles_;
  std::unordered_set<int> dirtyEdgeSet_, dirtyNodeSet_;
  std::unordered_set<std::string> dirtyTileSet_;
  std::vector<Finding> list_;
  /** (2.6 lane x) the operations of the player's patches the applier could not place */
  std::vector<Finding> orphans_;
  /** (2.6 lane x, second pass) the findings of the game's content and of the areas (routes, lessons, pictures); per tile, a hash of the patches' operations that take its buildings away */
  std::vector<Finding> content_;
  std::unordered_map<std::string, uint64_t> buildingsGone_;
  uint64_t goneOf_ = ~0ull;
  /** the junctions with a finding, where they are (a change near one checks it anew) */
  struct At {
    int id;
    double x, z;
  };
  std::vector<At> nodeFound_;
  bool stale_ = false;
  bool contentDirty_ = false;
  uint64_t version_ = 0;

  void scan();
  /** what lies round a box is to be checked anew: roads, junctions, tiles */
  void touchBox(double minX, double minZ, double maxX, double maxZ, double pad);
  void taintDirty();
  void dirtyEdge(int id);
  void dirtyNode(int id);
  void dirtyTile(const std::string& key);
  void rebuild();
};

/** What a finding is about, to be selected: the road, the junction, the sign or the thing (none: not loaded now). */
std::optional<Thing> findingThing(const Editor& ed, const Finding& f);

/** The step a fix of a finding makes (its first fix: `fix` ''); no operations: it cannot be made (any more). */
Step fixStep(Editor& ed, const Finding& f, const std::string& fix = "");
/** The finding fixed: one step.  False: the fix cannot be made. */
bool fixFinding(Editor& ed, const Finding& f, const std::string& fix = "");
/** Every finding given whose first fix is sure, fixed in one step (each thing once).  How many were fixed. */
int fixAll(Editor& ed, const std::vector<const Finding*>& findings);
/** (2.8.0) Try every algorithmic suggested fix in `findings` in one undoable step.  How many were applied. */
int trySuggestedAll(Editor& ed, const std::vector<const Finding*>& findings);

/**
 * A batch of finding fixes built up over several frames and put in force as one undoable step:
 * normal fixes are gathered into the step; orphaned operations and content fixes are applied when
 * the batch is finished (as `fixAll` does).  Used by the screen for large "Fix all" batches, so a
 * picture can be drawn and feedback shown between the single fixes.
 */
class FixBatch {
 public:
  explicit FixBatch(Editor& ed);
  ~FixBatch();
  FixBatch(const FixBatch&) = delete;
  FixBatch& operator=(const FixBatch&) = delete;

  /** Adds one fix (empty `fix`: the finding's first fix or its suggestion).  False: it cannot be made. */
  bool add(const Finding& f, const std::string& fix = "");
  /** Finishes and applies the gathered batch as one step `label` (e.g. "ed.step.fixAll").  How many fixes were made. */
  int apply(const std::string& label);
  /** How many normal fixes have been gathered into the pending step so far. */
  int added() const;
  bool empty() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace fs::ed
