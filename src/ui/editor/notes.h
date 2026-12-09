// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's notes and the measuring tape (docs/EDITOR.md 4.8; lane C, S6).
 *
 * "Notes" of the panel "More": a few words typed and put at the place the view looks at; the
 * list of the notes there are – each to be looked at, marked as dealt with (or open again) and
 * deleted; every note is a pin over the picture.
 *
 * "Measure": the taps on the ground are the points of a line – its length is said in the
 * tool's bar, and from three points on the area the line encloses; "keep as a note" writes the
 * numbers into a note at the line's middle.  Nothing of a measurement goes into the patch
 * unless it is kept so.
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/js.h"
#include "editor/editor.h"
#include "editor/snap.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct NotesHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew */
  std::function<void()> redraw;
  /** look at a place; where the view looks now */
  std::function<void(double x, double z)> goTo;
  std::function<std::array<double, 2>()> center;
  /** the ground's height (null: the tape is measured level) */
  std::function<double(double x, double z)> heightAt;
  /** (S6, richer measuring) how wide the road at a place is, kerb to kerb (NaN: no road there; null: not asked) */
  std::function<double(double x, double z)> roadWidth;
  /** (S6, snapping) the sheet's settings were changed */
  std::function<void(const SnapSettings& now)> snapChanged;
};

/** The length of a line of points (x, y, z, …), along the ground it was tapped on; the level area its points enclose (0 with fewer than three). */
double tapeLength(const std::vector<double>& xyz);
double tapeArea(const std::vector<double>& xyz);
/** (S6, richer measuring) From its first point straight to its last (m); how much higher the last lies than the first (NaN: a height is not known). */
double tapeStraight(const std::vector<double>& xyz);
double tapeRise(const std::vector<double>& xyz);
/** … the slope from the first to the last in per cent (NaN: not known, or they lie above each other); the angle between its last two pieces in degrees, 0 … 180 (NaN with fewer than three points). */
double tapeSlope(const std::vector<double>& xyz);
double tapeAngle(const std::vector<double>& xyz);

/** (2.6 lane x) the device's key of the dimension lines that stay: {"region": …, "lines": [{"p": [x, z, …], "w": "12.3 m"}]} */
inline constexpr const char* DIMLINES_KEY = "fahrsim2.editor.dimlines";

class NotesPanel {
 public:
  explicit NotesPanel(NotesHost host);

  /** the tape is out: its points so far (x, y, z, …) */
  bool measuring = false;
  std::vector<double> tape;
  // --- 2.6 lane x: the next note's kind ('' plain | 'todo' | 'ask' | 'fix' | 'idea'), "to myself only", and whether
  //     it is about the thing that is selected (asked only while something that can be changed is selected) ---
  std::string newCat;
  bool newOwn = false;
  bool newOfSelected = true;
  // --- 2.6 lane x: end ---

  void beginMeasure();
  void endMeasure();
  /** A tap on the ground while measuring: a point.  False: the tap is the shell's. */
  bool tapped(double x, double y, double z);
  /** The tape's numbers as a note at its middle (and the tape put away). */
  bool keepAsNote();
  // --- 2.6 lane x: dimension lines that stay – a tape kept as a line with its length, drawn dimmed over the picture
  //     until cleared; kept on the device for the map they were measured on (DIMLINES_KEY) ---
  struct KeptLine {
    std::vector<double> xz;
    std::string words;
  };
  std::vector<KeptLine> keptLines;
  /** The tape kept as a dimension line (and put away).  False: it has fewer than two points. */
  bool keepAsLine();
  /** Every dimension line taken away. */
  void clearLines();
  // --- 2.6 lane x: end ---

  /** The tool's bar while measuring (nothing otherwise). */
  void toolBar(const dom::El& into);
  /** The panel "Notes". */
  void panel(const dom::El& into);
  /** (S6) The sheet "Snapping": what a place tapped or dragged clings to – each a switch. */
  void snapPanel(const dom::El& into);
  /** the snapping in force (kept on the device) */
  SnapSettings snap;
  /** how wide the road at the tape's last point is (NaN: none) */
  double roadHere = JS_NAN;
  /** The notes as pins and the tape as a line, over the picture. */
  std::vector<ShellOutline> outlines() const;

 private:
  const NotesHost host;
  mutable uint64_t seen = ~0ull;
  mutable std::vector<patch::Note> cached;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  std::string measured() const;
  void again();
  void storeLines() const;
};

}  // namespace fs::ed
