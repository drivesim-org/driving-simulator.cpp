// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The terrain on the screen (docs/EDITOR.md 5.8 "Terrain"; lane C, slice R5) – an entry "Terrain" of the panel
 * "More", and two buttons in a road's inspector:
 *
 *  - **Brush**: raise / lower / flatten / smooth, its size and strength; flatten aims at a height picked by a tap
 *    ("Pick the height") or at the height where a stroke begins.  "Shape with a finger": a drag over the ground shapes
 *    it as the finger moves (the terrain follows at once – only the tiles and rows the brush touches are moved), and
 *    the stroke becomes one change when the finger is lifted; a tap is one dab.
 *  - **Mountain or hill**: its form (dome, cone, rugged), its size and its height at the top – "Mountain here" and a
 *    tap; "Hill inside an outline" – taps for its corners, then Finish; "Ramp between two places" – two taps (as wide
 *    as the brush).
 *  - **Roads**: keep their height (the ground fades to them) or follow the ground (the roads selected – or all that
 *    the change reaches – go up and down with it, their picture made anew).
 *  - A road's inspector: "Sink the ground under this road", "Lay the road onto the ground".
 */
#pragma once

#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/terrain.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct TerrainUiHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew (the tool's bar, the panel) */
  std::function<void()> redraw;
};

class TerrainUi {
 public:
  explicit TerrainUi(TerrainUiHost host);

  /** the tool that is armed: '' | 'brush' | 'pick' | 'mountain' | 'outline' | 'ramp' */
  std::string tool;
  /** an outline's corners, a ramp's first place (x, z, …) */
  std::vector<double> points;
  std::string message;
  // --- the choices ---
  TerrainBrush brush;
  std::string form = "dome";
  double mountainRadius = 60;
  double peak = 15;
  int seed = 1;
  /** roads follow the ground (false: they keep their height) */
  bool follow = false;

  void begin(const std::string& what);
  void cancel();
  bool finish();
  /** A tap on the ground (ShellHost::placeTap): false – no tool is armed. */
  bool tapped(double x, double y, double z);
  /** A drag on the ground (ShellHost::placeDrag): the brush takes it. */
  bool dragged(int phase, double x, double y, double z);

  void toolBar(const dom::El& into);
  void panel(const dom::El& into);
  /** More for a road's inspector: sink the ground under it, lay it onto the ground. */
  void roadExtra(const dom::El& into, const Thing& road);
  std::vector<ShellOutline> outlines() const;

  /** a stroke is being made (its change so far is in the tiles) */
  bool stroking() const { return stroke_ != nullptr; }
  // --- 2.6 lane n: a mountain's preview ---
  /** A mountain tapped is shown in the ground first (its change in the tiles, not yet a step): where it stands (x, z;
   *  empty: none yet).  Its size and height are changed in the tool's bar, another tap moves it, "Make it" (finish)
   *  makes it a step, Cancel takes it out of the ground. */
  std::vector<double> previewAt;
  /** the preview made anew where it is, with the size, height and form now */
  void previewAgain();
  // --- lane n: end ---

 private:
  const TerrainUiHost host;
  std::unique_ptr<TerrainChange> stroke_;
  double strokeHeight_ = std::numeric_limits<double>::quiet_NaN();
  double lastX_ = 0, lastZ_ = 0;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  /** the roads that follow a change in a box (empty: they keep) – and whether all of them do */
  std::vector<const Edge*> followers(const std::vector<double>& box) const;
  RoadKeep keepFor(double minX, double minZ, double maxX, double maxZ) const;
  /** one dab of the brush into the stroke */
  void dab(double x, double z);
  /** the stroke (or a form) becomes a step */
  bool commit(TerrainChange& change);
};

}  // namespace fs::ed
