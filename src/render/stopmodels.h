// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What stands at a stop and along the tram's way: the bench, the litter bin, the Sh 7 board the
 * front of the tram stops at, the St 5 and St 6 signs of the pantograph – one merged geometry
 * each, every colour a vertex colour, made once and shared by every stop that has one.  Models
 * stand on the ground at their origin with their front towards −z, as in the original.
 *
 * Still missing here (see docs/TRANSIT-SCENERY.md, in that order): the Zeichen 224 stop sign with
 * the name of the stop, the shelter, the masts and the wire of the overhead line, both signal
 * heads, the platform, the departure board – and `mergeStatic`, which folds a whole stop into one
 * mesh per material.
 *
 * Origin: src/render/stopmodels.ts @ v1.7.7
 */
#pragma once

#include <array>
#include <memory>
#include <vector>

#include "engine/engine.h"

namespace fs {

/** Which pictogram stands under the disc of Zeichen 224 (`stopSign`, once it is here). */
enum class StopKind { Bus, Tram, Both };

/**
 * Where people sit in a shelter of this width: points (x, z) in its frame for somebody sitting
 * (PersonPose::sit) facing the way the shelter faces.
 */
std::vector<std::array<double, 2>> shelterSeats(double width = 3.6);

/** Where people sit on a bench: points (x, z) in its frame, facing the way the bench faces. */
std::vector<std::array<double, 2>> benchSeats();

/** A park bench of wooden slats on two cast frames, 1.84 m long; the sitter faces −z. */
std::shared_ptr<Group> bench();

/** A litter bin with a rain cap, 0.95 m high, its opening towards −z. */
std::shared_ptr<Group> bin();

/** BOStrab Sh 7, the stop board where the front of the tram stops: a black H on white (0.5 × 0.6 m) on a post. */
std::shared_ptr<Group> stopBoard();

/** BOStrab St 6 "Stromabnehmer heben" (`raise`), else St 5 with the stripe across; on a pole, facing −z. */
std::shared_ptr<Group> pantographSign(bool raise);

}  // namespace fs
