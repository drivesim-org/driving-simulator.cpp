// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The junction view and the strip along a road on the screen (docs/EDITOR.md 5.5 (c), (d), slice R3; lane C).
 *
 * A junction is selected by a tap into its area (or "Junction at its start / end" of a road's inspector).  Its
 * sheet has four tabs, one shown at a time (a phone's sheet stays short): **Right of way** – each arm with an arrow
 * pointing where it lies, its road's name, and Priority · Give way · Stop · Right before left to tap (the signs
 * follow), the distance of its line; **Turns** – from each arm, a switch per arm to leave on (forbidden turns);
 * **Corners** – the radius of each corner (where the roads end follows); **Crossings** – none, a crossing without
 * markings or a zebra over each arm.  "Move" puts the junction elsewhere with a drag, its roads' ends with it.
 *
 * Under a road's rows, **Along the road**: what lies on it from its start to its end – crossings, zebras, humps,
 * raised tables, bumps, cushions, build-outs – as marks on a bar and as rows (moved along by steppers, taken
 * away), and buttons that add one where the road was tapped.  The marks are pins over the picture too.
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/junction.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct JunctionUiHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** is "Move" on (a drag puts the selected thing elsewhere)?  switched */
  std::function<bool()> moving;
  std::function<void(bool on)> setMoving;
  /** the screen is to be drawn anew */
  std::function<void()> redraw;
};

class JunctionUi {
 public:
  explicit JunctionUi(JunctionUiHost host);

  /** which tab of a junction's sheet is shown: 'roles' | 'turns' | 'lanes' (2.3) | 'corners' | 'crossings' */
  std::string tab = "roles";
  /** The sheet of a selected junction (kind 'node'). */
  void inspector(const dom::El& into, const Thing& thing);
  /** Under a selected road's rows: "Junction at its start / end", and the strip along it. */
  void roadExtra(const dom::El& into, const Thing& thing);
  /** The pins of what lies along the selected road. */
  std::vector<ShellOutline> outlines() const;

 private:
  const JunctionUiHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  dom::El stepper(const std::string& label, const std::string& value, std::function<void()> less, std::function<void()> more, const std::string& cls);
  void roles(const dom::El& into, const Node& n);
  void turns(const dom::El& into, const Node& n);
  void corners(const dom::El& into, const Node& n);
  void crossings(const dom::El& into, const Node& n);
  // --- 2.3, lane A: the control as its own choice (signs, right before left, lights), the arrows on the lanes ---
  void control(const dom::El& into, const Node& n);
  void lanes(const dom::El& into, const Node& n);
  /** why the junction could not be made a roundabout ('' none) – said under the control's row */
  std::string roundaboutWhy;
  // --- 2.6.x roads --- (the ring a roundabout is made with: its lanes, splitter islands on the roads coming in)
  int ringLanes = 1;
  bool ringSplitters = false;
  // --- roads: end ---
  // --- 2.3, lane A: end ---
  void along(const dom::El& into, const Thing& thing, const Edge& e);
  // --- 2.4, lane e: a road text's words; a mark of the strip dragged along it ---
  void roadText(const dom::El& into, const RoadFeature& f);
  void dragMark(const dom::El& mark, const dom::El& line, const RoadFeature& f, double len);
  // --- lane e: end ---
};

}  // namespace fs::ed
