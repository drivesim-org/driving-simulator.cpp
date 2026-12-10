// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.13 (lane trees): a tree of the map drawn with an imported model – one, or all of a kind in the view, an area,
 * the loaded tiles or the whole map – and back to the stock tree (docs/EDITOR.md 5.4 "Trees with a model – as built
 * (2.6.13)"; the record: patch/treemodel.h; the picker: ui/editor/trees.h; the drawing: render/treemodels.h).
 *
 * Every change is one step of the session (one "Undo"):
 *  - one tree: the tree `del` and the model `add` where it stood – its place, its turn, its height (the model sized to
 *    the stock tree's height; "own size": as imported); a tree that has a model already gets the other one (`set`);
 *  - all like it: one `area` with the rule `treeModel` (a set of models drawn at random, turned as the stock trees or
 *    at random, sized ± a share);
 *  - back: the model `del` and a tree of the stock kind and height `add` where it stood; all back: the area of the
 *    rule that made them taken away – or, for trees replaced one by one, every one of the loaded tiles with that model.
 *
 * (New in 2.6.13: there is no file of the original.)
 */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "patch/treemodel.h"

namespace fs::ed {

/** What a thing is as a tree: a tree of the map, or a model standing for one. */
struct TreeInfo {
  /** a tree of the tile's list (false: a model standing for a tree) */
  bool stock = true;
  /** the kind (patch::TREE_KINDS) and the height (m) of the stock tree */
  int kind = 0;
  double h = 10;
  /** a model's asset ('' a stock tree) */
  std::string asset;
  /** the area whose rule made it a model ('' none – replaced by itself, or a stock tree) */
  std::string rule;
};
/** none: it is no tree */
std::optional<TreeInfo> treeInfo(const Editor& ed, const Thing& t);

/** The kind's name: an editor text ("ed.tree.broadleaf" …). */
std::string treeKindKey(int kind);

/**
 * One tree drawn with `asset` from now on (one step): a stock tree is deleted and the model put where it stood – its
 * turn the stock tree's, sized to its height (`own`: as imported); a tree with a model gets this one instead.
 * Selected afterwards.  False: not a tree, not a model, or nothing changes.
 */
bool replaceTree(Editor& ed, const Thing& tree, const std::string& asset, bool own = false);
/** The model taken away and a tree of the stock kind and height put where it stood (one step).  False: it stands for no tree. */
bool backToStock(Editor& ed, const Thing& model);
/**
 * Every tree like this one back to the stock tree (one step): the area whose rule made it a model taken away, or – a
 * tree replaced by itself – every model of the loaded tiles with the same asset that stands for a tree.  How many
 * (of the loaded tiles; 0: nothing changed).
 */
int backAllToStock(Editor& ed, const Thing& model);

// --- all trees like this ---
/** a rectangle as an outline (x, z, …) */
std::vector<double> boxOutline(double x0, double z0, double x1, double z1);
/** the loaded tiles' rectangle */
std::vector<double> loadedOutline(const PickWorld& w);
/** the whole map: a square of 300 km round a place (larger than any map of the game) */
std::vector<double> mapOutline(double x, double z);
/** the ground the camera sees (the screen's corners on the plane at `groundY`, at most `reach` metres away) */
std::vector<double> viewOutline(const Camera& cam, double groundY, double reach = 400);
/** How many trees of the map of a kind (-1: every kind) stand in the outline in the loaded tiles (not those a patch planted). */
size_t treesLike(const PickWorld& w, int kind, const std::vector<double>& outline);
/** How many models stand for trees in the outline in the loaded tiles (with `asset`: that one; '' any). */
size_t modelTreesIn(const PickWorld& w, const std::vector<double>& outline, const std::string& asset = "");
/** A rule: the trees of a kind become these models (their bounds from the library), ± `spread` (0.2: 80 … 120 %), turned at random or as the stock trees. */
patch::TreeModelRule treeRule(int kind, const std::vector<std::string>& assets, bool own, double spread, bool turn, uint32_t seed);
/** Every tree of the rule's kind in the outline drawn with its models (one step: an `area`).  False: no models, or no outline. */
bool replaceAllLike(Editor& ed, const std::vector<double>& outline, const patch::TreeModelRule& rule);

// --- the picker's warning ---
/** Is a model heavy to draw as a tree (triangles, bytes)?  `phone`: a phone's measure. */
bool heavyTree(double triangles, double bytes, bool phone);
/** How many trees of it are drawn in full near the viewer (the rest: a lighter copy, far off a picture – render/treemodels.h). */
int fullTrees(double triangles, bool phone);

}  // namespace fs::ed
