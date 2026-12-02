// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor's baked things in the game (2.2, lane B – editor/tools/baked.h, docs/EDITOR.md 4.7): what
 * Game::onTile asks when a tile comes.  A header of its own, so that the hub's header stays as it is.
 */
#pragma once

#include <cstdint>
#include <vector>

namespace fs {

class Game;
struct LoadedTile;

/** A tile came: the buildings and the road paint that the patches in use take away are out of its picture. */
void editorBakedTile(Game& game, LoadedTile& tile);
/** The outlines of a tile's buildings for the collisions without the buildings a patch deleted (false: none is – the tile's own hold). */
bool editorBakedRings(Game& game, const LoadedTile& tile, std::vector<float>& pts, std::vector<uint16_t>& cnt, std::vector<uint8_t>& skip);

}  // namespace fs
