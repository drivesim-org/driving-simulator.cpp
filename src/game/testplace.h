// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (not in 1.7.7; the world editor, docs/EDITOR.md 5.8 "Test places", G1): a test place of a patch made into
 * what the practice yard's code drives on – its frame (game/ce.h YardFrame: anywhere on the map, in quarter
 * turns) and a layout of the basic tasks' kind (game/drills.h DrillLayout, id "place"): its surface, painted
 * lines or kerbs along its edge, the kit's cones, lines, kerbs, parked cars and the ramp of a hill start, the
 * start and the goal box.  The judge (DrillJudge with this layout) watches the edge, the kerbs and the parked
 * cars as in the basic tasks and is done when the car stands in the box with the handbrake on; the cones mark
 * the way (they are not hit, as on the class CE yard).
 */
#pragma once

#include <functional>

#include "game/ce.h"
#include "game/drills.h"
#include "game/lessonextra.h"
#include "patch/content.h"

namespace fs {

/** A lesson and a test place of a patch as the game has them (game/lessonextra.h). */
CustomLesson gameLessonOf(const patch::LessonRule& r);
TestPlace gameTestPlaceOf(const patch::TestPlaceRule& r);

/**
 * The game reads the lessons and test places of the patches – and their words – through `read` (the content of
 * the patches in use; null: none): sets customLessonsHook and lessonWordsHook (game/game_editor.cpp contentHooks).
 */
void lessonHooks(std::function<const patch::Content*()> read);

/** The layout of a test place (yard coordinates). */
DrillLayout testPlaceLayout(const TestPlace& place);

/** A test place while a lesson runs on it. */
struct LessonYard {
  TestPlace place;
  YardFrame frame;
  DrillLayout layout;

  explicit LessonYard(const TestPlace& p) : place(p), frame(p.yard), layout(testPlaceLayout(p)) {}
};

}  // namespace fs
