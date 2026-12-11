// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.13 (lane trees – "make sure editor can easily select model of stock tree and replace it to selected model from
 * polyhaven"): the screen of editor/tools/treemodel.h.
 *
 *  - **The sheet of a tree** (a tap on any tree of the map): "Replace with a model…" and "All trees like this…" at
 *    its top.  The sheet of a tree drawn with a model: its model (triangles, bytes), "Another model…", "All trees
 *    like this…", "Back to the stock tree", "All back to the stock tree".
 *  - **The picker** (a panel under the bar, phone-first – 44 px targets, the middle of the screen free): the link
 *    field (a pasted polyhaven.com link is opened at once), the models of the library – the last used first –, and
 *    Poly Haven's tree and plant models (a category, a search; the favourites first), each card with its triangles
 *    and its size before anything is downloaded; a model over the device's limits says so and offers the limits.  One
 *    tap on a model replaces the tree (its place, turn and height kept; "Own size" as an option) – one step.  A heavy
 *    model gets a warning with the numbers: how many trees of it are drawn in full, the rest lighter and far off as
 *    pictures (render/treemodels.h).
 *  - **All trees like this**: where – the view, the area the tree stands in, the loaded tiles, the whole map – each
 *    with the count of the trees of that kind there before anything is done; the models (one or several, drawn at
 *    random), turned as the stock trees or at random, sized ± 0 / 15 / 30 %; "Replace N trees" – one step.
 *
 * (New in 2.6.13: there is no file of the original.)
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/task.h"
#include "editor/editor.h"
#include "editor/tools/polyhaven.h"
#include "editor/tools/treemodel.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs::ed {

struct TreesHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew */
  std::function<void()> redraw;
  /** words in the hint line */
  std::function<void(const std::string& words)> say;
  /** a panel opened ('trees' the picker, 'assets' the library, '' none) */
  std::function<void(const std::string& name)> openPanel;
  /** the library opened at its tab "Limits" */
  std::function<void()> openLimits;
  /** is this a phone (the smaller limits and budgets)? null: no */
  std::function<bool()> phone;
  /** the ground the camera sees (an outline x, z, …; empty: not known) */
  std::function<std::vector<double>()> view;
};

class TreesUi {
 public:
  explicit TreesUi(TreesHost host);

  /** the tree the picker is for (as it was when it was opened) */
  std::optional<Thing> target;
  /** the picker replaces one tree (false) or all like it (true) */
  bool all = false;
  /** where "all like this" reaches: 'view' | 'area' | 'loaded' | 'map' */
  std::string scope = "view";
  /** the models chosen for "all like this" (one tap adds or takes away) */
  std::vector<std::string> chosen;
  /** each model at its own size; turned at random; sized ± this share */
  bool own = false;
  bool turn = false;
  double spread = 0.15;
  /** Poly Haven: the category, the words, what was found, busy, the last word */
  std::string category = "trees";
  std::string query;
  std::vector<PolyHit> hits;
  std::string hitsOf;
  bool busy = false;
  std::string status;
  std::string link;

  /** the sheet's rows for a tree, or a model standing for one */
  void extra(const dom::El& into, const Thing& thing);
  /** the picker */
  void panel(const dom::El& into);
  /** The picker opened for a tree (`allLike`: for all like it). */
  void open(const Thing& tree, bool allLike);

  /** A model of the library tapped: the tree replaced (one), or the model put into / taken out of the set (all).  True: done. */
  bool use(const std::string& asset);
  /** A Poly Haven model tapped: fetched (if it is not in the library), kept with its licence, used as `use` does. */
  Task<void> get(std::string slug, double polycount);
  /** A pasted link: a Poly Haven model fetched and used; anything else: said. */
  Task<void> openLink(std::string text);
  Task<void> pasteLink();
  /** Poly Haven's models of the category (and words) asked for */
  Task<void> browse();
  /** "All trees like this": the trees of the target's kind in the scope; replaced with the set (one step).  How many. */
  size_t count(const std::string& where) const;
  int replaceAll();
  /** the outline of a scope ('' none) */
  std::vector<double> outlineOf(const std::string& where) const;

 private:
  TreesHost host;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  // Deduplicate in-flight and completed background size lookups per (slug, maps) pair.
  std::set<std::string> askedBytes_;
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
  bool phone() const { return host.phone && host.phone(); }
  std::vector<std::string> recent() const;
  void remember(const std::string& asset) const;
  /** the target as it is now (the tiles may have been made anew) */
  std::optional<Thing> current() const;
  std::string sizeLine(double triangles, double bytes) const;
  void card(const dom::El& grid, const std::string& asset);
  void polyCard(const dom::El& grid, const PolyHit& h);
  void allRows(const dom::El& into);
};

}  // namespace fs::ed
