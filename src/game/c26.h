// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c: the state of what this lane adds to the game – the wheels' effects in a drive and in its replay
 * – kept beside Game (game.h names it only), so that game.h, which nearly everything includes, changes once.
 */
#pragma once

#include <memory>
#include <optional>

#include "game/game.h"
#include "game/replay.h"
#include "render/wheelfx.h"

namespace fs {

struct Game::C26 {
  /** tyre smoke, dust, road spray (render/wheelfx.h; in the scene from the first frame) */
  std::unique_ptr<WheelFx> wheelFx;
  /** the wheels of the replay now (none: not recorded, or no replay) */
  std::optional<ReplayFx> fx;
  /** the replay's seeks seen (ReplayView::seeks): on a new one what was laid goes */
  int seeks = 0;
  /** the replay's sound runs */
  bool sound = false;
};

}  // namespace fs
