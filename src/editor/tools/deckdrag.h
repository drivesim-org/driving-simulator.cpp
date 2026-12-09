// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.x (maps lane, from part H's list – docs/EDITOR.md 5.5 "A bridge's deck dragged in the 3D view"): the deck of
 * the selected bridge (the road of the selected tunnel) taken in the picture and pulled up or down.
 *
 * The editor's drags reach the tools as places on the ground; a deck's height is no place on the ground.  The shell
 * hands this tool the ray through the finger instead (`ShellHost::rayDrag`): a drag that begins within a few metres of
 * the selected structure's road (the ray's nearest approach to it) takes the deck; the finger's ray then meets the
 * upright plane through the place taken, facing the camera, and how far that meeting lies above or below the place
 * taken is the deck's lift – in the sheet's steps of 0.5 m.  While the finger moves the shell says the lift; when it
 * is lifted the deck is lifted by it, one step (`Editor::liftStructure`, as the sheet's − / + do: the junctions at its
 * ends and the ramps beyond with it).  A drag broken off lifts nothing.
 */
#pragma once

#include <array>
#include <functional>
#include <string>

#include "engine/math/linear.h"

namespace fs {
struct Edge;
}

namespace fs::ed {

class Editor;

/** A deck in hand. */
struct DeckDrag {
  /** the structure's road (-1: none in hand) */
  int edge = -1;
  /** the place taken (on the road's middle line), and the upright plane's facing (horizontal, towards the camera) */
  std::array<double, 3> at{0, 0, 0};
  std::array<double, 2> facing{0, 1};
  /** the lift so far (m, in steps of 0.5; + up) */
  double by = 0;
};

/** How near the finger's ray must pass the road for the deck to be taken (m). */
inline constexpr double DECK_REACH = 4;
/** The steps of the lift (m) – the sheet's. */
inline constexpr double DECK_STEP = 0.5;

/** Does the ray pass within `reach` of the road's middle line?  (`out`: the place taken, the facing; false: not near.) */
bool deckGrab(const Edge& e, const Vector3& origin, const Vector3& dir, DeckDrag& out, double reach = DECK_REACH);
/** The lift the ray gives: where it meets the upright plane through the place taken, above (+) or below it, to steps of 0.5 m. */
double deckLift(const DeckDrag& d, const Vector3& origin, const Vector3& dir);

/**
 * The drag as the shell hands it on (`phase` 0 begins – true: taken –, 1 on, 2 lifted, 3 broken off).  `say`: what the
 * shell shows while it is moved (the lift in metres, signed: "+1.5").  Taken only when the selected thing is a bridge or
 * a tunnel.
 */
bool deckDragged(Editor& ed, DeckDrag& d, int phase, const Vector3& origin, const Vector3& dir, const std::function<void(double by)>& say);

}  // namespace fs::ed
