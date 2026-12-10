// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Lessons and test places on the editor's screen (docs/EDITOR.md 5.8 "Lessons", G1 – 2.5; what is done is
 * editor/tools/lesson.h's, what is kept patch/content.h's):
 *
 *  - "More" → "Lessons": **New lesson**, the lessons of the patches (each opens its sheet; Try it; delete), the
 *    game's own (each offered or not, changed – its sheet starts from the game's lesson –, as in the game again),
 *    the test places (each opens its sheet) and **New test place here**.
 *  - A lesson's sheet: its title and introduction (the author's language; translations into others below), what it
 *    is – on the road, a test drive (as strict as the test), on a practice yard, on a test place –, then by kind:
 *    the steps on the road in order (right before left, a priority road, lights, a roundabout, a country road, the
 *    motorway, back to the start) and a set route driven first (an exam route); the basic tasks of class B or the
 *    tasks of class CE and where (the map's yard or a test place); the test place; the vehicles it is for; Try it.
 *  - A test place's sheet: its name, length, width, a quarter turn, moved to the middle of the view, its edge
 *    (painted or kerbs), the kit – cones, parked cars, lines, kerbs, a ramp, the start, the goal box, put by taps on
 *    the picture (a line, a kerb and a ramp by two) –, a piece taken away by a tap near it, a new lesson on it.
 */
#pragma once

#include <array>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "editor/editor.h"
#include "i18n/index.h"
#include "patch/content.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

struct LessonsHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** the screen is to be drawn anew */
  std::function<void()> redraw;
  std::function<void(double x, double z)> goTo;
  std::function<std::array<double, 2>()> center;
  /** the game's own lessons: their ids and titles – and one of them as a lesson of a patch would say it (to start a change from) */
  std::function<std::vector<std::pair<std::string, std::string>>()> ownLessons;
  std::function<patch::LessonRule(const std::string& id)> ownLesson;
  /** the set routes offered: their ids and names */
  std::function<std::vector<std::pair<std::string, std::string>>()> routes;
  /** what the game calls a basic task ("drill.<id>.name"), a kind of vehicle, a task of class CE */
  std::function<std::string(const std::string& id)> drillName;
  std::function<std::string(const std::string& kind)> vehicleName;
  std::function<std::string(const std::string& id)> taskName;
  /** (2.6 lane x) what a fault of the rule monitor is called ("Ran a red light") */
  std::function<std::string(const std::string& id)> faultName;
  /** the game's languages: code and name */
  std::function<std::vector<std::pair<std::string, std::string>>()> languages;
  /** the editor is left and the lesson begins */
  std::function<void(const std::string& id)> play;
  // --- 2.6.x lane editor: a route drawn for a lesson alone – its places go to `done` ---
  std::function<void(std::function<void(std::vector<patch::RoutePlace>)> done)> drawRoute;
  // --- 2.6.x lane editor: end ---
};

class LessonsUi {
 public:
  explicit LessonsUi(LessonsHost host);

  /** the lesson whose sheet is open (its id; '' the list), the test place whose sheet is open */
  std::string lesson;
  std::string place;
  /** the piece of the kit a tap puts on the test place ('' none armed): 'cone' | 'car' | 'line' | 'kerb' | 'ramp' | 'start' | 'goal' | 'remove' */
  std::string tool;
  /** a line's, a kerb's, a ramp's first tap (u, w – empty before it) */
  std::vector<double> first;
  std::string message;
  /** a tool was put away: the panel is to be opened again (the screen asks, and clears it) */
  bool reopen = false;
  /** the language a translation is added in (an index into the game's languages) */
  size_t lang = 0;

  void panel(const dom::El& into);
  void toolBar(const dom::El& into);
  /** A tap on the ground while a piece is put: False – the tap is the shell's. */
  bool tapped(double x, double y, double z);
  /** The test places, their goal boxes, the starts and the kit over the picture. */
  std::vector<ShellOutline> outlines() const;
  void arm(const std::string& kind);
  void cancel();

  /** The kinds of vehicle offered for a lesson. */
  static const std::vector<std::string>& vehicleKinds();

 private:
  const LessonsHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  const patch::LessonRule* findLesson(const std::string& id) const;
  const patch::TestPlaceRule* findPlace(const std::string& id) const;
  void listPanel(const dom::El& into);
  void lessonSheet(const dom::El& into, const patch::LessonRule& l);
  void placeSheet(const dom::El& into, const patch::TestPlaceRule& p);
  /** the lesson written anew with a change (the sheet stays on it) */
  void change(const patch::LessonRule& l);
  void changePlace(const patch::TestPlaceRule& p);
  dom::El textInput(const std::string& cls, const std::string& value, const std::string& label, size_t max, bool lines, std::function<void(const std::string&)> done) const;
};

}  // namespace fs::ed
