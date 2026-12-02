// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Areas with rules on the screen (docs/EDITOR.md 5.7; lane C, S7): "Areas and rules" of the panel
 * "More" – the areas there are, each to be shown and selected, and "New area": the taps on the
 * ground are its corners (a small bar says so and has "take back the last corner", "finish" and
 * "cancel"), the outline is drawn over the picture as it grows.  A selected area's inspector
 * has its rules as rows of big buttons – zone, built-up, street lights, traffic, people on foot,
 * lights out of order, no trees –, "put up the zone's signs" and "delete".
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct AreasHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew (the tool's bar, the panel) */
  std::function<void()> redraw;
  /** look at a place */
  std::function<void(double x, double z)> goTo;
};

class AreasPanel {
 public:
  explicit AreasPanel(AreasHost host);

  /** an outline is being drawn: its corners so far (x, z, …) */
  bool drawing = false;
  std::vector<double> points;
  /** what the last action said ('' nothing) */
  std::string message;

  /** "New area": the taps on the ground are corners from now on. */
  void begin();
  void cancel();
  /** The last corner taken back; the area finished (false: it has too few corners, or none that is an area). */
  void undoCorner();
  bool finish();
  /** A tap on the ground while drawing: a corner.  False: nothing is being drawn – the tap is the shell's. */
  bool tapped(double x, double y, double z);

  /** The tool's bar while an outline is drawn (nothing otherwise). */
  void toolBar(const dom::El& into);
  /** The panel "Areas and rules": "New area" and the list. */
  void panel(const dom::El& into);
  /** The inspector of a selected area. */
  void inspector(const dom::El& into, const Thing& area);
  /** The outlines over the picture: every area, the selected one marked, and the one being drawn. */
  std::vector<ShellOutline> outlines() const;

 private:
  const AreasHost host;
  mutable patch::AreaRules cache;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
};

}  // namespace fs::ed
