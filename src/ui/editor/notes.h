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

#include "editor/editor.h"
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
};

/** The length of a line of points (x, y, z, …), along the ground it was tapped on; the level area its points enclose (0 with fewer than three). */
double tapeLength(const std::vector<double>& xyz);
double tapeArea(const std::vector<double>& xyz);

class NotesPanel {
 public:
  explicit NotesPanel(NotesHost host);

  /** the tape is out: its points so far (x, y, z, …) */
  bool measuring = false;
  std::vector<double> tape;

  void beginMeasure();
  void endMeasure();
  /** A tap on the ground while measuring: a point.  False: the tap is the shell's. */
  bool tapped(double x, double y, double z);
  /** The tape's numbers as a note at its middle (and the tape put away). */
  bool keepAsNote();

  /** The tool's bar while measuring (nothing otherwise). */
  void toolBar(const dom::El& into);
  /** The panel "Notes". */
  void panel(const dom::El& into);
  /** The notes as pins and the tape as a line, over the picture. */
  std::vector<ShellOutline> outlines() const;

 private:
  const NotesHost host;
  mutable uint64_t seen = ~0ull;
  mutable std::vector<patch::Note> cached;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  std::string measured() const;
  void again();
};

}  // namespace fs::ed
