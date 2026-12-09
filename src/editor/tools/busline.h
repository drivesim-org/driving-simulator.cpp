// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The city buses' lines in the editor (docs/EDITOR.md 5.8 "Rails, stops, lines" – 2.5.0, lane z): the steps the
 * screen (ui/editor/buslines.h) makes, as operations of patch/busedit.h.
 *
 *  - **a new bus line** over bus stops tapped in order (two at least): its number ("B1" …), its colour, a headway
 *    timetable (every n minutes from … to …) – and the line back the other way, if asked; routed over the roads (the
 *    map's and those the editor made), refused where there is no way between two of its stops;
 *  - **a line's stops** (the map's lines too): one taken out, one put in where it fits best, the line re-routed over
 *    them; its number, colour, timetable; the line deleted.
 */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "patch/busedit.h"

namespace fs::ed {

class BusLineEditor {
 public:
  BusLineEditor(Editor& editor, patch::BusEdits& edits);

  /** the lines as the patches in use (the work in progress among them) have them now */
  const patch::BusResult& now();

  /** The bus stop place nearest a place within `reach` m (-1: none). */
  int stopNear(double x, double z, double reach);
  /** Where a bus calls for a stop place (its place and name; none: no such bus stop). */
  std::optional<patch::LineCall> callFor(int place);
  /** The lines (their numbers) that call within `reach` m of a place – the nearest first; at most `max`. */
  std::vector<int> linesNear(double x, double z, double reach, size_t max = 12);
  /** A line as the thing the editor selects (kind 'busline'); none: not there or gone. */
  std::optional<Thing> lineThing(int line);
  std::optional<Thing> find(const patch::Ref& ref);
  /** Does a line run (not taken away, a way over the roads)? */
  bool runs(int line);

  /**
   * A new line over the bus stop places tapped, routed over the roads – and `back` the same the other way.  False
   * (`why`): 'stops' fewer than two, 'way' no way over the roads between them.  The line is selected.
   */
  bool addLine(const std::vector<int>& places, const std::string& ref, const std::string& colour, const patch::Headway& every, bool back, std::string* why = nullptr);
  /** The line's call `k` taken out (re-routed).  False: fewer than two would be left. */
  bool removeCall(int line, int k);
  /** A stop place put into the line where it fits best (the least way round). */
  bool addCall(int line, int place);
  bool setCalls(int line, const std::vector<patch::LineCall>& calls, std::string* why = nullptr);
  // (2.6 lane n: `day` – 0 Monday to Friday, 1 Saturday, 2 Sundays and holidays: that day type's timetable alone, the
  //  others as they are; −1: all three alike.  A line that had the map's times gets all three in any case.)
  bool setHeadway(int line, const patch::Headway& every, int day = -1);
  /** 'ref' | 'colour' */
  bool setLine(int line, const std::string& key, const std::string& value);
  bool deleteLine(int line);
  /** a number for a new line nobody has yet ("B1", "B2" …) */
  std::string freeRef();

  std::string why;

 private:
  Editor& ed_;
  patch::BusEdits& be_;
  bool step(const std::string& label, const std::string& what, std::vector<patch::Op> ops, const patch::Ref& select);
  /** do these operations leave a line made or changed without a way? (a trial on a copy of the set) */
  bool routes(const std::vector<patch::Op>& ops);
};

}  // namespace fs::ed
