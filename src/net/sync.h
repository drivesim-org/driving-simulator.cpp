// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/net/sync.ts @ v1.7.7
/**
 * DriveSim progress-sync catalog (`DEVICE_SETTINGS`, `sharedSettings()`, and `kinds()`)
 * layered over Progressive Engine's generic offline-first 3-way sync engine (`net/progress_sync.h`).
 */
#pragma once

#include <string>
#include <vector>

#include "net/progress_sync.h"

namespace fs::net {

/** settings that belong to the device, not to the player: never sent, never taken over */
extern const std::vector<std::string> DEVICE_SETTINGS;

/** the shared part of the settings */
Json sharedSettings(const Json& all);

/** The kinds of progress the game has (and where each is in storage). */
const std::vector<KindDef>& kinds();

/** Ensure DriveSim's progress kinds are registered as the default for `ProgressSync`. */
inline const bool kDriveSimSyncKindsInit = (setDefaultSyncKinds(&kinds), true);

}  // namespace fs::net
