// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.13 (lane trees – "make sure editor can easily select model of stock tree and replace it to selected model from
 * polyhaven"; docs/EDITOR.md 5.4 "Trees with a model – as built (2.6.13)"): a tree of the map drawn with an imported
 * model.
 *
 * A replaced tree is a thing of the tile's objects – kind `model`, its asset `a`, its size `s`, its turn `yaw` –
 * that says which stock tree it stands for in its free parameter: `p` = "tree:<kind>:<height>" (`treeTag`).  So
 * the renderer draws it with the trees (instanced, with a far level: render/treemodels.h), the collision is a
 * trunk's and not the crown's box (patch/assets.cpp modelShape), and "Back to the stock tree" knows what to put
 * back.  Two ways to make one:
 *
 *  - one tree: a step of two operations – the tree `del`, the object `add` where it stood (editor/tools/treemodel.h);
 *  - all trees of a kind in an outline (the view, an area, the loaded tiles, the whole map): one `area` operation
 *    whose rule `treeModel` (`TreeModelRule`, below) the applier keeps in every tile as it is made
 *    (PatchSet::applyLists): the map's trees of that kind in the outline become such objects – the models drawn
 *    from a set at random, turned as the stock tree or at random, sized to the stock tree's height (or their own)
 *    times a factor drawn from a range.  The same rule gives the same things in every game.  Such an object is
 *    named "<patch id>:<the area's id>#<tile>.<the tree's number>", so a later operation can change or delete it
 *    like any thing; a tree an operation of the tile names (deleted, changed) is left to that operation.
 *
 *   {"op": "area", "id": "…", "p": [x, z, …], "rule": {"treeModel": {"kind": 0 (-1: every kind),
 *     "set": [{"a": asset, "w": weight, "b": [min x, y, z, max x, y, z]}, …], "own": false, "s": [from, to],
 *     "turn": false, "seed": n}}}
 *
 * (New in 2.6.13: there is no file of the original.)
 */
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "patch/fillset.h"
#include "platform/json.h"
#include "world/assets.h"
#include "world/tilefmt.h"

namespace fs::patch {

/** A model's height from its bounds (min x, y, z, max x, y, z) – its foot at 0 or at its lowest point. */
double boxHeight(const std::array<double, 6>& box);
/** The size a model is drawn at to be `h` metres high (`own`: as imported – 1). */
double treeScale(const std::array<double, 6>& box, double h, bool own);

struct TreeModelRule {
  /** the kind of tree (TREE_KINDS); -1 every kind */
  int kind = -1;
  /** the models, each with its weight and bounds (as a filling's set: patch/fillset.h) */
  std::vector<FillItem> set;
  /** each model at its own size (false: at the stock tree's height) */
  bool own = false;
  /** times a factor drawn between … and … (1: as said above) */
  double s0 = 1;
  double s1 = 1;
  /** turned at random (false: as the stock tree is) */
  bool turn = false;
  uint32_t seed = 1;
};
/** The rule `treeModel` of an area read (false: none, or nothing to choose from). */
bool treeRuleFrom(const Json& j, TreeModelRule& out);
Json treeRuleJson(const TreeModelRule& r);
/** Is this the record of an area whose only rule is `treeModel`? */
bool onlyTreeRule(const Json& rule);
/** The model the rule gives the tree at (x, z) (its index in `set`; -1: none). */
int treePick(const TreeModelRule& r, double x, double z);
/** The thing a tree becomes: the model at its place (y: the ground there, as the tree's record), turned and sized. */
TileObject treeModelObject(const std::string& asset, const std::array<double, 6>& box, bool own, double factor, double x, double y, double z, double h, int kind, double yaw);
/** … by a rule (the model, the turn and the size drawn from the place and the seed). */
TileObject treeModelObject(const TreeModelRule& r, double x, double y, double z, double h, int kind, double stockYaw);

}  // namespace fs::patch
