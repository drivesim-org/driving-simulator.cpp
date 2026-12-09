// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The city buses' lines on the screen (docs/EDITOR.md 5.8 "Rails, stops, lines" – 2.5.0, lane z): a part of the
 * panel "Rails, stops and lines" and the sheet of a bus line.  What is done is editor/tools/busline.h's.
 *
 *  - The panel: **New bus line** (its colour, every how many minutes from when to when, and the line back the other
 *    way chosen first; then its bus stops tapped in order, Finish), and the bus lines that call near the place looked
 *    at – each opens the line's sheet.
 *  - A bus line: its number and colour, its stops as a list – each can be taken out –, "Put a stop into the line" (a
 *    tap at the stop: where it fits best), its headway timetable (or the map's), delete.  The line's stops are drawn
 *    as a line over the picture.
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/busline.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct BusLinesUiHost {
  Editor* editor = nullptr;
  std::function<BusLineEditor*()> buses;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  /** where the view looks (the lines near there are listed) */
  std::function<std::array<double, 2>()> view;
  /** how many metres a finger's width is on the ground where the view looks */
  std::function<double()> reach;
  // --- 2.6 lane n ---
  /** a bus stop made where a line's stop is tapped and none is (its pole there, named after the street); false: none
   *  could be made.  Unset: "No bus stop there" as before. */
  std::function<bool(double x, double z)> newStop;
  // --- lane n: end ---
};

class BusLinesUi {
 public:
  explicit BusLinesUi(BusLinesUiHost host);

  /** '' | 'busline' (a new line's stops tapped) | 'buscall' (a stop put into `lineFor`) */
  std::string tool;
  std::vector<int> picked;
  patch::Headway every{6 * 3600, 22 * 3600, 15};
  /** (2.6 lane n) the day type the selected line's timetable is shown and changed for: −1 every day alike, 0 Monday to Friday, 1 Saturday, 2 Sundays and holidays */
  int day = -1;
  bool back = true;
  std::string colour = "#0069b4";
  int lineFor = -1;
  std::string message;

  void begin(const std::string& what);
  void cancel();
  bool finish();
  /** A tap on the ground: an armed tool's (false: none is armed). */
  bool tapped(double x, double y, double z);

  void toolBar(const dom::El& into);
  void panel(const dom::El& into);
  void lineInspector(const dom::El& into, const Thing& thing);
  std::vector<ShellOutline> outlines() const;

 private:
  const BusLinesUiHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  BusLineEditor* buses() const;
  void headwayRows(const dom::El& into, const patch::Headway& h, const std::function<void(const patch::Headway&)>& changed);
};

// --- 2.6 lane n ---
/**
 * A bus line drawn along the roads it drives (x, z, …): the centre lines of its ways in order, as far as their roads
 * are in the world – empty where the line has no way over the roads or none of its roads is loaded.
 */
std::vector<double> busLineOutline(const World* w, const patch::BusResult& r, int line);
// --- lane n: end ---

}  // namespace fs::ed
