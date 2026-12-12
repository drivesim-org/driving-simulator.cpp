// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/pedlights.ts @ v1.7.7
/**
 * Pedestrian traffic-light poles and push-button boxes (`PedPole`, `pedPoles`, `poleInReach`)
 * derived analytically from signalized road crossings (`XING_SIGNAL`) in `World::crossings`.
 *
 * Pipeline role & callers (6 source files):
 * - Recomputed on chunk load/edit and queried by pedestrian interaction (`game/game_foot.cpp`,
 *   `game/game_drive.cpp`, `game/game_frame.cpp`, `game/game.cpp`) and rendered with animated
 *   walk/don't-walk heads and "Signal kommt" indicator boxes by `render/pedlights.h`.
 *
 * Placement & orientation geometry:
 * - Emits two poles per signalized crossing (left kerb `side = +1`, right kerb `side = -1`),
 *   offset longitudinally `c->w / 2 + 0.8 m` outside the zebra/stripe width and laterally
 *   `edge.width / 2 + (sw > 0 ? 0.55 : 0.9) m`.
 * - Each pole's signal head (`yaw`) faces across the carriageway toward waiting pedestrians on
 *   the opposite kerb, while its call-button box (`boxYaw`) faces back along the kerb toward the stripes.
 */
#pragma once

#include <vector>

#include "world/types.h"

namespace fs {

class World;

struct PedPole {
  const CrossingJson* crossing = nullptr;
  /** the controller, and the group of the vehicles that cross the stripes (the pedestrians walk while it has red) */
  int controller = 0;
  int group = 0;
  double x = 0;
  double y = 0;
  double z = 0;
  /** the way the head faces (towards the people on the other kerb; 0 = north, + = left) */
  double yaw = 0;
  /** the way the button box faces (towards the stripes, along the kerb) */
  double boxYaw = 0;
};

/** The poles of the pedestrian lights of every signalised crossing that is loaded. */
std::vector<PedPole> pedPoles(const World& world);

/** The pole whose button is within reach of somebody standing at (x, z) – null if there is none. */
const PedPole* poleInReach(const std::vector<PedPole>& poles, double x, double z, double reach = 1.4);

}  // namespace fs
