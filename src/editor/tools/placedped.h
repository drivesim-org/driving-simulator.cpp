// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Editor operations for placeable pedestrians (2.8.0 – patch/placedped.h).
 * Each operation goes through Editor::add / Editor::apply so undo, redo, multi-select,
 * cross-tile moves, and .fspatch.json compaction work automatically.
 */
#pragma once

#include <optional>

#include "editor/editor.h"
#include "patch/placedped.h"

namespace fs::ed {

/** Read the placed-pedestrian spec of a selected Thing (nullopt if not kind 'ped'). */
std::optional<patch::PlacedPedSpec> placedPedOf(const Thing& thing);

/** Place a new pedestrian object at (x, z) facing `yaw` with `spec`. */
bool placePed(Editor& ed, double x, double z, double yaw, const patch::PlacedPedSpec& spec);

/** Update `TileObject::p` on a selected placed pedestrian in one undoable step. */
bool setPlacedPed(Editor& ed, const Thing& thing, const patch::PlacedPedSpec& spec);

}  // namespace fs::ed
