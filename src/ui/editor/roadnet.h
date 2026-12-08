// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The road's structure on the screen (docs/EDITOR.md 5.5, slice R2; lane A): in the inspector of a selected road
 * "Delete road", "Change its line" – the points of its middle line drawn over the picture, to be pulled about
 * (a tap on the line makes one more; its ends stay at its junctions) –, "Cut here" (where the road was tapped),
 * at either end "Join with the road before / after it" (a junction of two roads) and "One junction with the one
 * near its start / end" (another junction within 25 m), and on a carriageway of a dual road "Make one road of both
 * directions".  "New road" of the panel More: its places tapped one after the other (the snapping sheet applies), its
 * kind chosen in the tool's bar – from a street to a footway –; it joins the roads it starts, ends on or crosses.
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct RoadNetHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew (the tool's bar, the inspector) */
  std::function<void()> redraw;
  /** how many metres a finger's width is on the ground where the view looks (null: 3) */
  std::function<double()> reach;
};

class SectionStrip;

class RoadNetTool {
 public:
  explicit RoadNetTool(RoadNetHost host);

  /** the section strip at the top of a road's sheet (ui/editor/section.h) */
  std::shared_ptr<SectionStrip> section;

  // --- a road's middle line changed: its points pulled about, one more, one fewer ---
  bool reshaping = false;
  /** the line as it is being changed (x, y, z, …), and the point in hand (-1: none) */
  std::vector<double> line;
  int point = -1;
  /** "Change its line" of the selected road. */
  bool beginReshape();
  void cancelReshape();
  /** The line as it is now becomes the road's (one step). */
  bool finishReshape();
  /** The point in hand taken out (not an end; false: none is in hand, or only the ends are left). */
  bool removePoint();
  // --- 2.4, lane e: the whole line moved sideways ("shift the road", "align it to the picture" – a drag on the line
  // between its points), a kerb dragged onto the picture ("widen / narrow to the picture": width and line in one step) ---
  /** the carriageway as it is being changed, and as it was (m) */
  double width = 0, width0 = 0;
  /** The line moved `d` metres to the left of its arrow (negative: right); its ends stay at their junctions. */
  bool shiftBy(double d);
  /** The kerb on `side` (+1 left, −1 right of its arrow) moved `by` metres outwards: wider, and the middle with it. */
  bool kerbBy(int side, double by);
  // --- lane e: end ---

  // --- a new road drawn: its places tapped one after the other ---
  bool drawing = false;
  /** the places so far (x, z, …) and the kind it is to be (Editor::roadKinds) */
  std::vector<double> points;
  std::string kind = "street";
  /** (2.4, lane x – N1) how it meets the roads it crosses: "join" | "over" | "under" ('': as its kind – ui/editor/structure.h crossingFor) */
  std::string crossing;
  /** (v24-fix3) the choices (kind, lanes, crossing) unfolded in the bar – folded they are one button that says them */
  bool optsOpen = false;
  /** "New road" (the panel More): the taps on the ground are its places from now on. */
  void beginNew();
  void cancelNew();
  void undoPoint();
  /** The road as drawn becomes one (one step; false: too short – the bar says so). */
  bool finishNew();

  /** A tap on the ground while a line is changed or a road drawn (true: it was the tool's). */
  bool tapped(double x, double y, double z);
  /** A drag on the ground (ShellHost::placeDrag): a point under the finger goes with it. */
  bool dragged(int phase, double x, double y, double z);
  /** The tool's bar while a line is changed. */
  void toolBar(const dom::El& into);
  /** The selected road's line while it is changed (over the picture). */
  std::vector<ShellOutline> outlines() const;
  /** What can be done to the structure of a selected road (under its inspector's rows); the section strip at its top. */
  void inspector(const dom::El& into, const Thing& thing);

 private:
  const RoadNetHost host;
  std::array<double, 3> pointWas{};
  // --- 2.4, lane e: what the finger holds while the line is changed (0 a point, 1 the line, 2 the left kerb, 3 the right one) ---
  int holding = 0;
  std::vector<double> held;
  double heldAt = 0, heldWidth = 0, rampA = 6, rampB = 6;
  // --- lane e: end ---
  /** what the last action said, and of which road ('' nothing) */
  std::string message;
  int messageFor = -1;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  double reach() const;
  /** the road being changed is still the one selected */
  bool still() const;
};

}  // namespace fs::ed
