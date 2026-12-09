// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The section strip of a selected road (docs/EDITOR.md 5.5 (a), slice R2; lane A): at the top of the road's sheet,
 * the road from left to right as it is seen looking along its arrow – pavement, cycle track, verge, parking, kerb,
 * cycle lane, hard strip, the lanes (each with the way it is driven), and the same on the right; a carriageway of a
 * dual road has the median on the side of the other.  Each band as wide as it is (at least a finger's width).
 *
 *   - a tap on a band selects it: its width with a stepper (the lanes: each of them), its choices (the kerb raised /
 *     lowered / flush, where the cars stand and how, an advisory or red cycle lane, a paved verge with trees, what
 *     the median holds), "Remove"; a lane: "Another lane this way";
 *   - "+" at either end: what that side could have more of;
 *   - "Presets": a town street with pavements, with parking, a main road with cycle lanes, a rural road, two lanes
 *     each way, a one-way street;
 *   - the quick fixes: "No pavement here" (left / right / both), the pavements' width on both sides at once, the
 *     sides swapped, one side copied onto the other, the section copied and pasted onto other roads.
 *
 * Every change is one step for every road selected (a road that runs the other way gets it turned round), and the
 * road with its junctions is made anew at once (Editor::changeRoads).
 */
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "editor/editor.h"
#include "editor/tools/section.h"
#include "ui/editor/roadnet.h"

namespace fs::ed {

class SectionStrip {
 public:
  explicit SectionStrip(RoadNetHost host_) : host(std::move(host_)) {}

  /** The strip of the road selected (several: of the first one), into the sheet. */
  void draw(const dom::El& into, const Thing& thing);

  /** the band selected ('' none): its kind, side and (a lane) which */
  std::string band;
  int side = 0;
  int lane = 0;
  /** the list of what can be added on a side is open (-1 left, 1 right, 0 none); the presets' list */
  int adding = 0;
  bool presets = false;
  /** 2.5.0 (lane z): why the road could not be made 2+1 ('' none) */
  std::string passingNote;
  /** a section copied (and the way its road ran there) */
  std::optional<Section> copied;
  double copiedDx = 1, copiedDz = 0;

  // --- 2.3: "Applies to" – the whole road, or a stretch of it (metres from its start; Editor::changeStretch) ---
  bool stretch = false;
  double from = 0, to = 0;
  // --- 2.3: end ---

  /** A change of the section, for every road selected (in the frame of the one shown) – or (`stretch`) for the stretch of the one road selected.  False: nothing changed. */
  bool change(const std::function<bool(Section&)>& edit, const Json& flags = Json());
  /** The section copied onto every road selected. */
  bool paste();

 private:
  RoadNetHost host;
  /** the road the strip was last drawn for (another one: nothing selected in it) */
  int road = -1;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  void drawBand(const dom::El& into, const Section& s, const Thing& thing);
  // --- 2.3: a lane's arrows and lines; a band's boundary dragged; the stretch a change applies to ---
  void drawLane(const dom::El& into, const Section& s, const Thing& thing);
  void drawStretch(const dom::El& into, const Thing& thing);
  /** a grip on a band's boundary: dragged, the band is wider or narrower – one step when it is let go */
  void grip(const dom::El& band, const Band& b);
  // --- 2.3: end ---
};

}  // namespace fs::ed
