// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Rails, stops and lines on the screen (docs/EDITOR.md 5.8 "Rails, stops, lines"; N3, N4 – 2.4, lane t): an entry of
 * the panel "More", the sheets of a track, a stop and a line, and a button in a road's sheet where a track runs in
 * it.  What is done is editor/tools/rail.h's.
 *
 *  - The panel: **New track** (its kind and wire chosen first; then its places tapped, Finish), **New stop** (who
 *    calls and what it has chosen first; then a tap where it stands – its name is the street's, changed in its sheet),
 *    **New line** (its stops tapped in order; every how many minutes, from when to when, and the line back the other
 *    way), and the lines of the map – each opens the line's sheet.
 *  - A track (a tap on it beside the roads, or "The track here" in a road's sheet): what runs on it, the overhead
 *    wire, double ↔ single track, "Lay the rails on what is under them", a bridge of its own (here; its ends − / +),
 *    the lines on it, delete.
 *  - A stop (a tap at its pole): its name, who calls, what it has (shelter, bench, bin, board, tactile paving, light),
 *    the lines that call, delete.
 *  - A line: its number and colour, its stops as a list – each can be taken out (asked: with or without the stop
 *    itself) –, "Put a stop into the line" (a tap at the stop), its headway timetable, delete.
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/rail.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct TransitUiHost {
  Editor* editor = nullptr;
  /** the editor's rails, stops and lines (null: not there – a map without them yet) */
  std::function<RailEditor*()> rails;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew (the tool's bar, the sheet) */
  std::function<void()> redraw;
  std::function<void(double x, double z)> goTo;
  /** how many metres a finger's width is on the ground where the view looks */
  std::function<double()> reach;
  /** the name of the street nearest a place ('' none) – a new stop's first name */
  std::function<std::string(double x, double z)> streetName;
  /** does a place lie on a road's carriageway (a tap there is the road's)? */
  std::function<bool(double x, double y, double z)> onRoad;
};

class TransitUi {
 public:
  explicit TransitUi(TransitUiHost host);

  /** the tool that is armed: '' | 'track' | 'stop' | 'line' | 'call' | (2.5.0, lane z) 'point' – a point of a track moved */
  std::string tool;
  /** a new track's places (x, z, …); a new line's stops (stop places) */
  std::vector<double> points;
  std::vector<int> picked;
  // --- the choices ---
  int trackKind = RAIL_TRAM;
  bool wire = true;
  int stopKind = STOP_FLAG_TRAM;
  int stopLook = STOP_FLAG_SHELTER | STOP_FLAG_BENCH | STOP_FLAG_BIN | STOP_FLAG_BOARD | STOP_FLAG_LIT;
  patch::Headway every{6 * 3600, 22 * 3600, 10};
  bool back = true;
  std::string colour = "#e3000f";
  /** (2.5.0, lane z) the track whose point is moved ('point'), and the point picked (-1: not yet) */
  int pointPiece = -1, pointK = -1;
  /** the line a stop is put into ('call') */
  int lineFor = -1;
  /** (2.6 lane n) the day type the selected line's timetable is shown and changed for: −1 every day alike, 0 Monday to Friday, 1 Saturday, 2 Sundays and holidays */
  int day = -1;
  /** the stop of a line asked about (taken out?), and whether the stop goes with it */
  int askLine = -1, askCall = -1;
  bool askWithStop = false;
  std::string message;

  void begin(const std::string& what);
  void cancel();
  bool finish();
  /** A tap on the ground (ShellHost::placeTap): an armed tool's – or, with none, a track or a stop there beside the roads. */
  bool tapped(double x, double y, double z);

  void toolBar(const dom::El& into);
  void panel(const dom::El& into);
  void railInspector(const dom::El& into, const Thing& thing);
  void stopInspector(const dom::El& into, const Thing& thing);
  void lineInspector(const dom::El& into, const Thing& thing);
  /** A road's sheet: "The track here" where a track runs in it. */
  void roadExtra(const dom::El& into, const Thing& thing);
  std::vector<ShellOutline> outlines() const;

 private:
  const TransitUiHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  RailEditor* rails() const;
  /** the headway's rows (every, first, last), changing `h` and calling `changed` */
  void headwayRows(const dom::El& into, const patch::Headway& h, const std::function<void(const patch::Headway&)>& changed);
  std::string whyText(const std::string& why) const;
};

}  // namespace fs::ed
