// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Pavements, paths, parking and the ground on the screen (docs/EDITOR.md 5.5, 5.7, 5.8; lane B, slice R4) – three
 * entries of the panel "More":
 *
 *  - **Parking**: what the bays are for (car / bus / disabled) and how they stand (side by side / at an angle / one
 *    behind the other); "New parking area" – the taps are its corners, "Finish" fills it with bays –, "Single bay"
 *    – a tap puts one there, at a kerb along the road; the parking areas there are, each to be looked at.  A
 *    parking area's inspector: its bays counted, what they are for, how they stand, rows the other way, bays for
 *    the disabled −/+, how many cars stand in them, lines painted or not, its outline changed, delete.
 *  - **Paths and pavements**: width and surface, "New footpath" / "New pavement" – the taps are its places –, "No
 *    people on foot here" – an outline; a tap onto a path the map drew into the ground selects it: "Delete",
 *    "Make it a path one can change" (a footway of the network in its place).  A footway's inspector has its width
 *    −/+ and its surface.
 *  - **Ground**: what the ground becomes (no grass, lawn, meadow, paved, asphalt, gravel), the brush's width,
 *    "Paint with a finger" – each stroke one step – or "Draw an outline".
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

struct GroundUiHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew (the tool's bar, the panel) */
  std::function<void()> redraw;
  /** look at a place */
  std::function<void(double x, double z)> goTo;
  /** how many metres a finger's width is on the ground where the view looks (null: 3) */
  std::function<double()> reach;
  /** the way the view looks (a yaw: 0 north; null: north) – a single bay away from roads stands square to it */
  std::function<double()> viewYaw;
  /** the inspector of an area that is not a parking area (lane C's) */
  std::function<void(const dom::El& into, const Thing& thing)> areaInspector;
  /** "Change the outline" of the selected area (lane C's tool) */
  std::function<bool()> reshape;
};

class GroundUi {
 public:
  explicit GroundUi(GroundUiHost host);

  /** the tool that is armed: '' | 'parking' | 'bay' | 'path' | 'pavement' | 'nopeople' | 'paint' | 'cover' */
  std::string tool;
  /** the corners, places or the stroke so far (x, z, …) */
  std::vector<double> points;
  /** what the last action said ('' nothing) */
  std::string message;
  // --- the choices of the panels ---
  std::string bayKind = "car";
  int angle = 90;
  double pathWidth = 2.5;
  int pathMaterial = -1;
  std::string cover = "bare";
  double brush = 4;

  /** A tool armed (the taps on the ground are its own from now on). */
  void begin(const std::string& what);
  void cancel();
  void undoPoint();
  /** What was drawn becomes the thing (false: too little was drawn). */
  bool finish();
  /** A tap on the ground (ShellHost::placeTap): false – no tool is armed, the tap is the shell's. */
  bool tapped(double x, double y, double z);
  /** A drag on the ground (ShellHost::placeDrag): painting takes it. */
  bool dragged(int phase, double x, double y, double z);

  void toolBar(const dom::El& into);
  void parkingPanel(const dom::El& into);
  void pathsPanel(const dom::El& into);
  void groundPanel(const dom::El& into);
  /** An area's inspector: a parking area's own, any other lane C's. */
  void areaInspector(const dom::El& into, const Thing& area);
  /** A path of the ground. */
  void pathInspector(const dom::El& into, const Thing& path);
  /** More for a road's inspector: a footway's width and surface. */
  void roadExtra(const dom::El& into, const Thing& road);
  /** What is being drawn, over the picture. */
  std::vector<ShellOutline> outlines() const;

 private:
  const GroundUiHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  double reach() const;
  /** a row of choices: label, each value with its words, which is on, what a press does */
  template <class V>
  void choices(const dom::El& into, const std::string& cls, const std::string& label, const std::vector<std::pair<V, std::string>>& list, const V& now,
               const std::function<void(const V&)>& press);
  /** a value with − and + beside it */
  void stepper(const dom::El& into, const std::string& cls, const std::string& label, const std::string& value, std::function<void()> less, std::function<void()> more,
               bool canLess = true, bool canMore = true);
};

}  // namespace fs::ed
