// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The screens of collision (docs/EDITOR.md 5.8 "Collision", slice B3; lane F – the model: editor/tools/collision.h):
 *
 *  - the layer "Collision" (in Layers; off until asked for): what collides near the place looked at, as lines over the
 *    picture – red what collides, grey and dashed what is switched off, cyan the patches' own boxes and posts; a tap on
 *    a box, a post or a wall selects it;
 *  - "Add": an invisible barrier (a box) or post (a cylinder) where one taps next;
 *  - the inspector of a box or post: box / cylinder, width, length, height, turned, moved to where one taps, deleted;
 *    of a wall: its collision on or off;
 *  - for a thing, a building, several things: their collision on or off, and a box put round a thing.
 */
#pragma once

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct CollisionHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew (a tool armed: with the picture free) */
  std::function<void()> redraw;
  /** a finger's width on the ground where the view looks (m) */
  std::function<double()> reach;
  /** where the view looks */
  std::function<std::array<double, 2>()> center;
};

class CollisionUi {
 public:
  explicit CollisionUi(CollisionHost host);

  /** the tool that takes the next tap: '' none | 'place' (a new box or post there) | 'move' (the selected one goes there) */
  std::string tool;
  /** what 'place' puts: a post (a cylinder), else a box */
  bool placeCyl = false;

  /** Is the Collision layer shown? */
  bool shown() const;
  /** the lines of the layer, every picture (none while it is hidden) */
  std::vector<ShellOutline> outlines() const;
  /** A tap on the ground: a tool's, or a box / post / wall of the layer selected.  False: the shell's. */
  bool tapped(double x, double y, double z);
  /** The armed tool's bar. */
  void toolBar(const dom::El& into);
  /** The inspector of a box or post ('collider') and of a wall ('wall'). */
  void inspector(const dom::El& into, const Thing& thing);
  /** Under the inspector of one thing (a sign, an object, a tree, a car, a building): its collision, a box round it. */
  void extra(const dom::El& into, const Thing& thing);
  /** In the inspector of several things: collision on or off for all of them. */
  void many(const dom::El& into, const std::vector<Thing>& things);
  /** The tiles of "Add": a barrier, a post (`close`: the panel is shut first). */
  void addTiles(const dom::El& grid, const std::function<void()>& close);
  void cancel();
  // --- 2.6 lane x (lane s's leftovers): a corner of the selected box, or a post's rim, pulled with a finger ---
  /**
   * A drag on the ground (ShellHost::placeDrag: 0 a finger went down and moves, 1 on, 2 lifted, 3 broken off).  Taken
   * when it begins on a corner of the selected box – the corner across stays where it is, the box keeps its turn –
   * or on the rim of the selected post (it grows round its middle).  Lifted: one step.
   */
  bool dragged(int phase, double x, double y, double z);
  /** the corner in hand (0 … 3; 4: a post's rim; -1: none) and the shape as it would be now */
  int corner = -1;
  patch::CollShape pulled;
  /** The shape with corner `c` (4: the rim) pulled to (x, z). */
  static patch::CollShape pullCorner(const patch::CollShape& s, int c, double x, double z);
  // --- 2.6 lane x: end ---

 private:
  CollisionHost host;
  /** the lines as last made, and what they were made for (made anew when the view went a few metres, or something changed) */
  mutable std::string drawnFor_;
  mutable std::vector<ShellOutline> drawn_;
  std::string t(const std::string& key, const TrParams& params = {}) const { return host.t ? host.t(key, params) : key; }
  void again() const {
    if (host.redraw) host.redraw();
  }
  dom::El stepper(const std::string& label, const std::string& value, const std::string& key, std::function<void(int)> by) const;
  /** (2.6 lane x) … with the number in a field one can type into (the phone's number keys), between −/+ */
  dom::El typedStepper(const std::string& label, double value, const std::string& key, double lo, double hi, std::function<void(int)> by, std::function<void(double)> typed) const;
};

}  // namespace fs::ed
