// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Lessons and test places in the editor (docs/EDITOR.md 5.8 "Lessons", G1; 2.5): the frame of a test place – a
 * practice yard put anywhere, in quarter turns, as game/ce.h YardFrame lays the map's yard – and the kit's pieces
 * put on it by taps on the picture.  (The Editor's steps are in editor/tools/lesson.cpp; the screen is
 * ui/editor/lessons.h.)
 */
#pragma once

#include <array>
#include <string>
#include <vector>

#include "patch/content.h"

namespace fs::ed {

/** A place of the world in a test place's frame (u along it, w across) – and back (as game/ce.h YardFrame). */
std::array<double, 2> placeToLocal(const patch::TestPlaceRule& t, double x, double z);
std::array<double, 2> placeToWorld(const patch::TestPlaceRule& t, double u, double w);
/** a heading of the frame in the world's terms (yaw 0 = "north", positive = to the left) */
double placeYawToWorld(const patch::TestPlaceRule& t, double yaw);

/** The test place's outline in the world (x, z, … – four corners) and that of its goal box. */
std::vector<double> placeOutline(const patch::TestPlaceRule& t);
std::vector<double> placeGoalOutline(const patch::TestPlaceRule& t);

/**
 * A tap on the picture puts a piece of the kit there (`kind` 'cone' | 'car' | 'line' | 'kerb' | 'ramp' – a line,
 * a kerb, a ramp take two taps: `first` the first one's place, empty before it), or moves the start ('start' – it
 * faces the goal) or the goal box ('goal').  False: the place is not on the test place (nothing changed).
 */
bool placeTap(patch::TestPlaceRule& t, const std::string& kind, double x, double z, std::vector<double>& first);

/** The piece of the kit nearest to a place within `within` metres (-1: none). */
int pieceNear(const patch::TestPlaceRule& t, double x, double z, double within);

/** what a lesson's kind asks for is there (the steps, the tasks, the test place) – what `putLesson` accepts */
bool lessonUsable(const patch::LessonRule& l);

}  // namespace fs::ed
